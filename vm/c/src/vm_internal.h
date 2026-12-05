/*
 * vm_internal.h - what the parts of the VM share: addresses, traps, the budget, and the native library's entry points.
 * Not public.
 *
 * Convention: a helper that can fail returns an int "trap code": 0 for success, a cl_trap kind for a trap, or
 * CL_TRAP_POWER_LOSS when the HAL reports CL_FATAL (a power loss or an uncontained failure: no result, VEX-43).
 */
#ifndef CL_VM_INTERNAL_H
#define CL_VM_INTERNAL_H

#include "cl_vm.h"
#include "memory.h"

#define CL_TRAP_POWER_LOSS 0x100

/** A HAL status as a trap code, or 0 for CL_OK (BC-37). */
int cl_hal_trap(cl_status status);

/** Takes units from the budget, or traps if there aren't as many left (VEX-42). Every instruction does. */
static inline int cl_charge(cl_vm *vm, uint32_t units)
{
	if (vm->budget < units) {
		return CL_TRAP_EXHAUSTED;
	}
	vm->budget -= units;
	return 0;
}

/** What bytes cost: one unit for every block of 16 that they start (BC-35). */
uint32_t cl_blocks(uint32_t bytes);

/* The native library (natives.c): BC-21 and VEX-48. */
int cl_native_call(cl_vm *vm, uint16_t number);
void cl_natives_end_command(cl_vm *vm);
void cl_natives_drop_session(cl_vm *vm);
bool cl_native_known(uint16_t number, bool test_natives);

#endif
