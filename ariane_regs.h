#ifndef ARIANE_REGS_H
#define ARIANE_REGS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// PCI IDs
#define ARIANE_PCI_VENDOR_ID 0x6769u
#define ARIANE_PCI_DEVICE_ID 0x0001u
#define ARIANE_PCI_REVISION 0x01u

// Identification values
#define ARIANE_REG_MAGIC_VALUE 0x41524E31u // "ARN1"
#define ARIANE_REG_VERSION_VALUE 0x00010000u

// BAR0 MMIO register offsets
#define ARIANE_REG_MAGIC 0x0000u
#define ARIANE_REG_VERSION 0x0004u      // RO: (major << 16) | minor
#define ARIANE_REG_WAVE_WIDTH 0x0008u   // RO: architectural wave width (8)
#define ARIANE_REG_VRAM_SIZE_LO 0x000Cu // RO: BAR2 VRAM size low 32 bits
#define ARIANE_REG_VRAM_SIZE_HI 0x0010u // RO: BAR2 VRAM size high 32 bits
#define ARIANE_REG_SCRATCH 0x0014u      // RW: software scratch register

#define ARIANE_REG_CTRL 0x0040u          // RW: command processor control
#define ARIANE_REG_STATUS 0x0044u        // RO: GPU status flags
#define ARIANE_REG_FAULT_CODE 0x0048u    // RO: latched fault code
#define ARIANE_REG_FAULT_PC 0x004Cu      // RO: faulting wave PC
#define ARIANE_REG_FAULT_WAVE_ID 0x0050u // RO: faulting wave ID
#define ARIANE_REG_IRQ_STATUS 0x0054u    // RW1C: pending IRQ bits
#define ARIANE_REG_IRQ_MASK 0x0058u      // RW: enabled IRQ bits

#define ARIANE_REG_RING_BASE_LO 0x0080u  // RW: ring DMA IOVA low 32 bits (64B aligned)
#define ARIANE_REG_RING_BASE_HI 0x0084u  // RW: ring DMA IOVA high 32 bits
#define ARIANE_REG_RING_SIZE 0x0088u     // RW: ring entry count (power of two >= 2)
#define ARIANE_REG_RING_HEAD 0x008Cu     // RO: GPU consumer index (0..ring_size-1)
#define ARIANE_REG_RING_TAIL 0x0090u     // RW: host producer index (0..ring_size-1, doorbell)
#define ARIANE_REG_FENCE_DONE_LO 0x0094u // RO: last completed 64-bit fence low
#define ARIANE_REG_FENCE_DONE_HI 0x0098u // RO: last completed 64-bit fence high
#define ARIANE_REG_FENCE_DMA_LO 0x009Cu  // RW: optional host fence writeback IOVA low
#define ARIANE_REG_FENCE_DMA_HI 0x00A0u  // RW: optional host fence writeback IOVA high

#define ARIANE_CTRL_ENABLE (1u << 0)
#define ARIANE_CTRL_RESET (1u << 1)

#define ARIANE_STATUS_BUSY (1u << 0)
#define ARIANE_STATUS_FAULT (1u << 1)

#define ARIANE_IRQ_COMPLETE (1u << 0)
#define ARIANE_IRQ_FAULT (1u << 1)

#define ARIANE_MSIX_VEC_COMPLETE 0u
#define ARIANE_MSIX_VEC_FAULT 1u

	typedef enum ArianeFaultCode
	{
		ARIANE_FAULT_NONE = 0,
		ARIANE_FAULT_ILLEGAL_INSTRUCTION = 100,
		ARIANE_FAULT_INVALID_REGISTER_ENCODING = 101,
		ARIANE_FAULT_INVALID_SYSTEM_VALUE_ID = 102,
		ARIANE_FAULT_INVALID_INSTRUCTION_FETCH = 103,
		ARIANE_FAULT_MISALIGNED_MEMORY_ACCESS = 104,
		ARIANE_FAULT_OUT_OF_BOUNDS_MEMORY = 105,
		ARIANE_FAULT_NON_UNIFORM_BARRIER = 106,
		ARIANE_FAULT_BARRIER_MISMATCH = 107,
		ARIANE_FAULT_BARRIER_DEADLOCK = 108,
		ARIANE_FAULT_SHARED_MEMORY_DATA_RACE = 109,
		ARIANE_FAULT_STEP_LIMIT_EXCEEDED = 110,
		ARIANE_FAULT_DMA_ERROR = 120,
		ARIANE_FAULT_INVALID_RING_CONFIG = 121,
		ARIANE_FAULT_INVALID_COMMAND = 122,
		ARIANE_FAULT_OUT_OF_HOST_MEMORY = 123,
	} ArianeFaultCode;

	typedef enum ArianeRingOpcode
	{
		ARIANE_CMD_NOP = 0,
		ARIANE_CMD_FENCE = 1,
		ARIANE_CMD_DMA_TO_VRAM = 2,
		ARIANE_CMD_DMA_FROM_VRAM = 3,
		ARIANE_CMD_COPY_VRAM = 4,
		ARIANE_CMD_FILL_VRAM = 5,
		ARIANE_CMD_DISPATCH = 6,
	} ArianeRingOpcode;

	// Fixed 64 byte ring command descriptor in guest DMA memory
	typedef struct ArianeRingCmd
	{
		uint32_t opcode;
		uint32_t flags;
		union
		{
			struct
			{
				uint64_t value;
			} fence;

			struct
			{
				uint64_t host_dma_addr;
				uint32_t vram_addr;
				uint32_t size;
			} dma;

			struct
			{
				uint32_t src_addr;
				uint32_t dst_addr;
				uint32_t size;
				uint32_t reserved;
			} copy_vram;

			struct
			{
				uint32_t dst_addr;
				uint32_t size;
				uint32_t data;
				uint32_t reserved;
			} fill_vram;

			struct
			{
				uint32_t program_addr;       // 8-byte aligned VRAM address
				uint32_t program_inst_count; // Number of instructions
				uint32_t constant_addr;      // VRAM address of Constant memory
				uint32_t constant_size;      // Constant memory byte length
				uint32_t shared_mem_bytes;   // Per-workgroup LDS byte length
				uint32_t reserved;
				uint32_t workgroup_size[3];
				uint32_t num_workgroups[3];
			} dispatch;

			uint8_t raw[56];
		} u;
	} ArianeRingCmd;

#ifdef __cplusplus
}
#endif

#endif
