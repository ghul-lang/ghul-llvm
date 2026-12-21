; A cell that starts a thread that never finishes, and leaves it running.

@marker = global i8 0

declare ptr @"$ghul_host_thread_start"(ptr, i64)

define i32 @"$ghul_entry"() {
  %thread = call ptr @"$ghul_host_thread_start"(ptr @marker, i64 0)
  ret i32 0
}
