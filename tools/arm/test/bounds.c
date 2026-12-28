/* bounds.c -- for a build with -fsanitize=bounds,null,... -fsanitize-minimal-runtime: names each place once (addresses; addr2line has the lines). */
#include <stdint.h>
void arm_log(const char* fmt, ...);
static void at(const char* what, void* pc) { static void* seen[512]; static int n; int i; for (i = 0; i < n; i++) if (seen[i] == pc) return; if (n < 512) seen[n++] = pc; arm_log("BOUNDS %s %p\n", what, pc); }
#define H(n) void __ubsan_handle_##n##_minimal(void) { at(#n, __builtin_return_address(0)); }
H(out_of_bounds) H(local_out_of_bounds) H(type_mismatch) H(divrem_overflow) H(shift_out_of_bounds) H(builtin_unreachable) H(missing_return) H(alignment_assumption) H(pointer_overflow) H(vla_bound_not_positive) H(load_invalid_value) H(float_cast_overflow) H(nonnull_arg)
