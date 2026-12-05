/*
 * interpreter.h - the interpreter loop (vm/bytecode.md, VEX-19, VEX-39).
 */
#ifndef CL_INTERPRETER_H
#define CL_INTERPRETER_H

#include "cl_vm.h"

/**
 * Runs the function at index as an entry, with its argument cells, until its frame ends or it traps. The result is its
 * outcome. After a trap, the VM's cleanup has run (VEX-40).
 */
cl_result cl_run(cl_vm *vm, uint16_t index, const uint32_t *cells, uint32_t cell_count);

#endif
