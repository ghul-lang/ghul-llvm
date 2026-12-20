; The same calls where the program's entry is its own and it calls the foreign
; code that calls back by name.

declare i32 @run(i1)
declare i32 @$ghul_host_argument_count()

; Makes a main in foreign code a link error.
@$ghul_own_main = external constant i8
@own_main = private constant ptr @$ghul_own_main
@llvm.used = appending global [1 x ptr] [ptr @own_main], section "llvm.metadata"

define i32 @$ghul_entry() {
  %count = call i32 @$ghul_host_argument_count()
  %leave = icmp sgt i32 %count, 0
  %status = call i32 @run(i1 %leave)
  ret i32 %status
}
