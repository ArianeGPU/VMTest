#ifndef ARIANE_SIM_ABI_H
#define ARIANE_SIM_ABI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define ARIANE_SIM_ABI_VERSION 1u

	typedef enum ArianeLogLevel
	{
		ARIANE_LOG_ERROR = 0,
		ARIANE_LOG_WARN = 1,
		ARIANE_LOG_INFO = 2,
		ARIANE_LOG_DEBUG = 3,
	} ArianeLogLevel;

	typedef enum ArianeStepResult
	{
		ARIANE_STEP_IDLE = 0,
		ARIANE_STEP_RUNNING = 1,
		ARIANE_STEP_FAULT = 2,
	} ArianeStepResult;

	typedef struct ArianeHost
	{
		uint32_t abi_version;
		uint32_t struct_size;

		void* context;

		// Direct pointer to BAR2 VRAM backing store
		void* vram;
		uint64_t vram_size;

		bool (*dma_read)(void* context, uint64_t dma_addr, void* dst, size_t size);
		bool (*dma_write)(void* context, uint64_t dma_addr, const void* src, size_t size);

		void (*raise_irq)(void* context, uint32_t vector);
		void (*set_intx)(void* context, bool asserted);
		void (*schedule_step)(void* context);

		void (*log)(void* context, ArianeLogLevel level, const char* message);
	} ArianeHost;

	// Exported by libmercure_sim
	typedef struct ArianeModel
	{
		uint32_t abi_version;
		uint32_t struct_size;

		void* (*create)(const ArianeHost* host);
		void (*destroy)(void* device);
		void (*reset)(void* device);

		uint64_t (*mmio_read)(void* device, uint64_t offset, unsigned size);
		void (*mmio_write)(void* device, uint64_t offset, uint64_t value, unsigned size);

		ArianeStepResult (*step)(void* device, uint64_t budget);
	} ArianeModel;

	typedef const ArianeModel* (*ArianeGetModelFn)(uint32_t abi_version);

#define ARIANE_GET_MODEL_SYMBOL "ariane_get_model"

#ifdef __cplusplus
}
#endif

#endif
