; A cell that writes a line through the runtime, then never returns.

@line = private unnamed_addr constant [6 x i16] [i16 119, i16 114, i16 111, i16 116, i16 101, i16 10]

@spin = internal global i32 0

declare void @"$ghul_host_write"(ptr, i32, i32)

define i32 @"$ghul_entry"() {
entry:
  call void @"$ghul_host_write"(ptr @line, i32 6, i32 1)
  br label %loop

loop:
  store volatile i32 1, ptr @spin
  br label %loop
}
