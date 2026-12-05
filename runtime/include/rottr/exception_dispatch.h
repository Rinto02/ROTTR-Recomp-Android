// C8: Windows x64 structured exception handling on top of se_unwind.
//
// The dispatcher builds a CONTEXT and EXCEPTION_RECORD on the guest stack,
// runs first-chance vectored handlers as guest code, then the unhandled
// exception filter, and terminates the process when nothing handles the
// exception. NtContinue reloads the CPU state from a guest CONTEXT. The
// table-driven unwind helpers (RtlLookupFunctionEntry / RtlVirtualUnwind /
// RtlUnwindEx) use the image's .pdata unwind table.
#pragma once

#include "rottr/guest.h"
#include "rottr/x64_runtime.h"

#include <cstdint>

namespace rottr {

// AddVectoredExceptionHandler / RemoveVectoredExceptionHandler.
uint64_t addVectoredExceptionHandler(uint64_t first, uint64_t guestAddress);
uint64_t removeVectoredExceptionHandler(uint64_t handle);

// UnhandledExceptionFilter / SetUnhandledExceptionFilter.
void setUnhandledExceptionFilter(uint64_t guestAddress);
uint64_t getUnhandledExceptionFilter();

// Raises a guest exception through the dispatcher. Returns true when a
// handler requested EXCEPTION_CONTINUE_EXECUTION (the CPU has been reloaded
// from the possibly-modified CONTEXT).
bool raiseGuestException(rottr_cpu& cpu, const X64GuestMemory& memory,
                         uint64_t code, uint64_t flags,
                         uint64_t exceptionAddress, uint64_t info0 = 0,
                         uint64_t info1 = 0, uint32_t numberParameters = 2,
                         bool fromHostCall = false);

// NtContinue: reload the CPU state from a guest CONTEXT. Returns false on a
// fault reading the CONTEXT.
bool continueGuestExecution(rottr_cpu& cpu, const X64GuestMemory& memory,
                            uint64_t contextAddress);

// __fastfail (int 0x29): terminate the process with the fast-fail code.
void raiseFailFast(rottr_cpu& cpu, uint64_t code);

// RtlCaptureContext: write the current CPU state into a guest CONTEXT.
bool captureGuestContext(rottr_cpu& cpu, const X64GuestMemory& memory,
                         uint64_t contextAddress);

// RtlLookupFunctionEntry: returns a guest pointer to a RUNTIME_FUNCTION for
// `controlPc` (built on the guest stack) and writes the image base to
// `imageBasePtr`, or 0 when no unwind info is available.
uint64_t rtlLookupFunctionEntry(rottr_cpu& cpu, const X64GuestMemory& memory,
                                uint64_t controlPc, uint64_t imageBasePtr);

// RtlVirtualUnwind: unwinds one frame described by the guest CONTEXT at
// `contextRecord` using the image's .pdata. Returns the language handler
// routine address (0 when none).
uint64_t rtlVirtualUnwind(rottr_cpu& cpu, const X64GuestMemory& memory,
                          uint64_t imageBase, uint64_t controlPc,
                          uint64_t contextRecord);

// RtlUnwindEx: walks frames from the current context, invoking each frame's
// language handler as guest code, until `targetFrame` is reached or no unwind
// info remains. Returns 1 on success, 0 on a fault.
uint64_t rtlUnwindEx(rottr_cpu& cpu, const X64GuestMemory& memory,
                     uint64_t targetFrame, uint64_t targetIp,
                     uint64_t exceptionRecord, uint64_t contextRecord);

}  // namespace rottr