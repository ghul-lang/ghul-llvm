; A cell that asks for a thread and defines no `$ghul_thread_entry`, loaded
; where no cell before it defined one: the thread doesn't start, so it ends
; with 3, and with 4 if one started.

declare ptr @"$ghul_host_thread_start"(ptr, i64)

define i32 @"$ghul_entry"() {
  %thread = call ptr @"$ghul_host_thread_start"(ptr null, i64 0)
  %none = icmp eq ptr %thread, null
  %status = select i1 %none, i32 3, i32 4
  ret i32 %status
}
