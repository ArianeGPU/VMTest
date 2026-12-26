#include "qemu/osdep.h"

#include <dlfcn.h>

#include "hw/pci/msix.h"
#include "hw/pci/pci_device.h"
#include "hw/pci/pcie.h"
#include "hw/qdev-properties.h"
#include "hw/resettable.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/timer.h"

#include "ariane_regs.h"
#include "ariane_sim_abi.h"

#define TYPE_ARIANE_PCI "ariane-pci"
OBJECT_DECLARE_SIMPLE_TYPE(ArianePciState, ARIANE_PCI)

// 64 KiB BAR0 so it spans at least one full page on 4K, 16K, and 64K kernels
#define ARIANE_MMIO_BAR_SIZE (64u * 1024u)
#define ARIANE_MSIX_VECTORS 4u
// Gen1 Mercure Global memory uses 32 bit byte addresses (max 4 GiB)
#define ARIANE_MAX_VRAM_MB 4096u

struct ArianePciState
{
	PCIDevice parent_obj;

	// Device properties (-device ariane-pci,model=...,vram_mb=...)
	char* model_path;
	uint32_t vram_mb;
	uint32_t step_budget;
	uint32_t step_interval_us;

	// PCI BARs
	MemoryRegion mmio_mr;
	MemoryRegion vram_mr;

	// Cooperative simulation timer
	QEMUTimer* step_timer;

	// Dynamically loaded simulator
	void* dl_handle;
	const ArianeModel* model;
	void* sim;
	ArianeHost host;

	bool pcie_cap_ready;
};

static bool ariane_host_dma_read(void* ctx, uint64_t dma_addr, void* dst, size_t size)
{
	ArianePciState* s = ctx;
	return pci_dma_read(PCI_DEVICE(s), dma_addr, dst, size) == MEMTX_OK;
}

static bool ariane_host_dma_write(void* ctx, uint64_t dma_addr, const void* src, size_t size)
{
	ArianePciState* s = ctx;
	return pci_dma_write(PCI_DEVICE(s), dma_addr, src, size) == MEMTX_OK;
}

static void ariane_host_raise_irq(void* ctx, uint32_t vector)
{
	ArianePciState* s = ctx;
	PCIDevice* pdev = PCI_DEVICE(s);

	if(msix_enabled(pdev))
	{
		if(vector < ARIANE_MSIX_VECTORS)
			msix_notify(pdev, vector);
	}
	else
		pci_set_irq(pdev, 1);
}

static void ariane_host_set_intx(void* ctx, bool asserted)
{
	ArianePciState* s = ctx;
	PCIDevice* pdev = PCI_DEVICE(s);

	if(!msix_enabled(pdev))
		pci_set_irq(pdev, asserted ? 1 : 0);
}

static void ariane_host_schedule_step(void* ctx)
{
	ArianePciState* s = ctx;

	if(s->step_timer && !timer_pending(s->step_timer))
	{
		int64_t now = qemu_clock_get_us(QEMU_CLOCK_VIRTUAL);
		timer_mod(s->step_timer, now);
	}
}

static void ariane_host_log(void* ctx, ArianeLogLevel level, const char* message)
{
	(void)ctx;
	if(!message)
		return;

	switch(level)
	{
		case ARIANE_LOG_ERROR:
			error_report("ariane-pci: %s", message);
			break;
		case ARIANE_LOG_WARN:
			warn_report("ariane-pci: %s", message);
			break;

		default:
			info_report("ariane-pci: %s", message);
			break;
	}
}

static void ariane_step_cb(void* opaque)
{
	ArianePciState* s = opaque;

	if(!s->model || !s->sim || !s->model->step)
		return;

	ArianeStepResult res = s->model->step(s->sim, s->step_budget);
	if(res == ARIANE_STEP_RUNNING)
	{
		int64_t next = qemu_clock_get_us(QEMU_CLOCK_VIRTUAL) + s->step_interval_us;
		timer_mod(s->step_timer, next);
	}
}

static uint64_t ariane_mmio_read(void* opaque, hwaddr addr, unsigned size)
{
	ArianePciState* s = opaque;

	if(!s->model || !s->sim || !s->model->mmio_read)
		return 0;
	return s->model->mmio_read(s->sim, (uint64_t)addr, size);
}

static void ariane_mmio_write(void* opaque, hwaddr addr, uint64_t val, unsigned size)
{
	ArianePciState* s = opaque;

	if(!s->model || !s->sim || !s->model->mmio_write)
		return;
	s->model->mmio_write(s->sim, (uint64_t)addr, val, size);
}

static const MemoryRegionOps ariane_mmio_ops = {
    .read       = ariane_mmio_read,
    .write      = ariane_mmio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 8,
    },
    .impl = {
        .min_access_size = 4,
        .max_access_size = 8,
    },
};

static void ariane_cleanup_sim(ArianePciState* s)
{
	if(s->step_timer)
	{
		timer_del(s->step_timer);
		timer_free(s->step_timer);
		s->step_timer = NULL;
	}

	if(s->sim && s->model && s->model->destroy)
		s->model->destroy(s->sim);
	s->sim = NULL;
	s->model = NULL;

	if(s->dl_handle)
	{
		dlclose(s->dl_handle);
		s->dl_handle = NULL;
	}
}

static void ariane_realize(PCIDevice* pdev, Error** errp)
{
	ArianePciState* s = ARIANE_PCI(pdev);
	Error* local_err = NULL;

	if(!s->model_path || s->model_path[0] == '\0')
	{
		error_setg(errp, "ariane-pci: 'model' property (path to simulator shared library) is required");
		return;
	}

	if(s->vram_mb == 0 || s->vram_mb > ARIANE_MAX_VRAM_MB || (s->vram_mb & (s->vram_mb - 1)) != 0)
	{
		error_setg(errp, "ariane-pci: 'vram_mb' must be a power of two in 1..%u (got %u)", ARIANE_MAX_VRAM_MB, s->vram_mb);
		return;
	}

	if(s->step_budget == 0)
		s->step_budget = 4096;

	// Advertise legacy INTA# for fallback if guest doesn't enable MSI-X
	pci_config_set_interrupt_pin(pdev->config, 1);

	// Expose PCIe endpoint capability when plugged into a PCIe bus (q35 / virt)
	if(pci_is_express(pdev))
	{
		if(pcie_endpoint_cap_init(pdev, 0) < 0)
		{
			error_setg(errp, "ariane-pci: failed to initialize PCIe endpoint capability");
			return;
		}
		s->pcie_cap_ready = true;
	}

	// BAR0 (+BAR1): 64-bit MMIO control registers (64 KiB)
	memory_region_init_io(&s->mmio_mr, OBJECT(s), &ariane_mmio_ops, s, "ariane.mmio", ARIANE_MMIO_BAR_SIZE);
	pci_register_bar(pdev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY | PCI_BASE_ADDRESS_MEM_TYPE_64, &s->mmio_mr);

	// BAR2 (+BAR3): 64-bit prefetchable VRAM
	uint64_t vram_bytes = (uint64_t)s->vram_mb * 1024u * 1024u;
	memory_region_init_ram(&s->vram_mr, OBJECT(s), "ariane.vram", vram_bytes, &local_err);
	if(local_err)
	{
		error_propagate(errp, local_err);
		goto fail;
	}

	pci_register_bar(
	    pdev, 2, PCI_BASE_ADDRESS_SPACE_MEMORY | PCI_BASE_ADDRESS_MEM_TYPE_64 | PCI_BASE_ADDRESS_MEM_PREFETCH, &s->vram_mr);

	// BAR4: MSI-X table & PBA
	if(msix_init_exclusive_bar(pdev, ARIANE_MSIX_VECTORS, 4, &local_err) < 0)
	{
		error_propagate(errp, local_err);
		goto fail;
	}

	for(unsigned i = 0; i < ARIANE_MSIX_VECTORS; i++)
		msix_vector_use(pdev, i);

	// Load the simulator shared library
	s->dl_handle = dlopen(s->model_path, RTLD_NOW | RTLD_LOCAL);
	if(!s->dl_handle)
	{
		error_setg(errp, "ariane-pci: dlopen('%s') failed: %s", s->model_path, dlerror());
		goto fail;
	}

	ArianeGetModelFn get_model = (ArianeGetModelFn)dlsym(s->dl_handle, ARIANE_GET_MODEL_SYMBOL);
	if(!get_model)
	{
		error_setg(errp, "ariane-pci: missing symbol '%s' in '%s': %s", ARIANE_GET_MODEL_SYMBOL, s->model_path, dlerror());
		goto fail;
	}

	s->model = get_model(ARIANE_SIM_ABI_VERSION);
	if(!s->model)
	{
		error_setg(errp, "ariane-pci: %s(%u) returned NULL", ARIANE_GET_MODEL_SYMBOL, ARIANE_SIM_ABI_VERSION);
		goto fail;
	}

	if(s->model->abi_version != ARIANE_SIM_ABI_VERSION || s->model->struct_size < sizeof(ArianeModel))
	{
		error_setg(errp,
		           "ariane-pci: ABI mismatch (got v%u, size %u; expected v%u, size %zu)",
		           s->model->abi_version,
		           s->model->struct_size,
		           ARIANE_SIM_ABI_VERSION,
		           sizeof(ArianeModel));
		goto fail;
	}

	if(!s->model->create || !s->model->destroy || !s->model->mmio_read || !s->model->mmio_write)
	{
		error_setg(errp, "ariane-pci: ArianeModel is missing required callbacks");
		goto fail;
	}

	s->step_timer = timer_new_us(QEMU_CLOCK_VIRTUAL, ariane_step_cb, s);

	s->host = (ArianeHost){
		.abi_version = ARIANE_SIM_ABI_VERSION,
		.struct_size = sizeof(ArianeHost),
		.context = s,
		.vram = memory_region_get_ram_ptr(&s->vram_mr),
		.vram_size = vram_bytes,
		.dma_read = ariane_host_dma_read,
		.dma_write = ariane_host_dma_write,
		.raise_irq = ariane_host_raise_irq,
		.set_intx = ariane_host_set_intx,
		.schedule_step = ariane_host_schedule_step,
		.log = ariane_host_log,
	};

	s->sim = s->model->create(&s->host);
	if(!s->sim)
	{
		error_setg(errp, "ariane-pci: model->create() returned NULL");
		goto fail;
	}

	return;

fail:
	ariane_cleanup_sim(s);

	if(msix_present(pdev))
	{
		msix_unuse_all_vectors(pdev);
		msix_uninit_exclusive_bar(pdev);
	}

	if(s->pcie_cap_ready)
	{
		pcie_cap_exit(pdev);
		s->pcie_cap_ready = false;
	}
}

static void ariane_reset_hold(Object* obj, ResetType type)
{
	(void)type;
	ArianePciState* s = ARIANE_PCI(obj);
	PCIDevice* pdev = PCI_DEVICE(obj);

	if(s->step_timer)
		timer_del(s->step_timer);

	if(!msix_enabled(pdev))
		pci_set_irq(pdev, 0);

	if(s->model && s->sim && s->model->reset)
		s->model->reset(s->sim);
}

static void ariane_exit(PCIDevice* pdev)
{
	ArianePciState* s = ARIANE_PCI(pdev);

	ariane_cleanup_sim(s);

	if(msix_present(pdev))
	{
		msix_unuse_all_vectors(pdev);
		msix_uninit_exclusive_bar(pdev);
	}

	if(s->pcie_cap_ready)
	{
		pcie_cap_exit(pdev);
		s->pcie_cap_ready = false;
	}
}

static Property ariane_properties[] = {
	DEFINE_PROP_STRING("model", ArianePciState, model_path),
	DEFINE_PROP_UINT32("vram_mb", ArianePciState, vram_mb, 64),
	DEFINE_PROP_UINT32("step_budget", ArianePciState, step_budget, 4096),
	DEFINE_PROP_UINT32("step_interval_us", ArianePciState, step_interval_us, 100),
	DEFINE_PROP_END_OF_LIST(),
};

static void ariane_class_init(ObjectClass* klass, void* data)
{
	(void)data;
	DeviceClass* dc = DEVICE_CLASS(klass);
	PCIDeviceClass* k = PCI_DEVICE_CLASS(klass);
	ResettableClass* rc = RESETTABLE_CLASS(klass);

	k->realize = ariane_realize;
	k->exit = ariane_exit;
	k->vendor_id = ARIANE_PCI_VENDOR_ID;
	k->device_id = ARIANE_PCI_DEVICE_ID;
	k->revision = ARIANE_PCI_REVISION;
	k->class_id = PCI_CLASS_DISPLAY_3D; // Render only 3D controller (no VGA)

	rc->phases.hold = ariane_reset_hold;

	set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
	device_class_set_props(dc, ariane_properties);
}

static InterfaceInfo ariane_interfaces[] = {
	{ INTERFACE_PCIE_DEVICE },
	{ INTERFACE_CONVENTIONAL_PCI_DEVICE },
	{},
};

static const TypeInfo ariane_info = {
	.name = TYPE_ARIANE_PCI,
	.parent = TYPE_PCI_DEVICE,
	.instance_size = sizeof(ArianePciState),
	.class_init = ariane_class_init,
	.interfaces = ariane_interfaces,
};

static void ariane_register_types(void)
{
	type_register_static(&ariane_info);
}

type_init(ariane_register_types)
