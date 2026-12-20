; main, as a C program has one, calling a compiled program's functions by name.
; With an argument, the program is ended from a thread.

declare i32 @run(i1)

define i32 @main(i32 %argc, ptr %argv) {
  %leave = icmp sgt i32 %argc, 1
  %status = call i32 @run(i1 %leave)
  ret i32 %status
}
