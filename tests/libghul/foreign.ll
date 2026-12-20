; A function foreign code calls by name, as a compiled program defines one:
; `churn` builds a list of `count` nodes on the collected heap, so collections
; happen during the calls, and answers the sum of what it finds in the list.
; It keeps the thread's number of calls in the thread's slot, which it answers
; through `calls`. There is no $ghul_entry: main is in another object.

declare i32 @$ghul_foreign_enter()
declare void @$ghul_foreign_leave(i32)
declare ptr @$ghul_alloc(i64)
declare ptr @$ghul_alloc_atomic(i64)
declare ptr @$ghul_host_thread_state()
declare void @$ghul_host_thread_set_state(ptr)
declare void @say(ptr, i32)

%node = type { ptr, i64 }

@swept = private constant [7 x i8] c"swept\0A\00"

define internal ptr @build(i64 %count) noinline {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %head = phi ptr [ null, %entry ], [ %node, %loop ]
  %node = call ptr @$ghul_alloc(i64 16)
  store ptr %head, ptr %node
  %value_at = getelementptr %node, ptr %node, i32 0, i32 1
  store i64 %i, ptr %value_at
  %next = add i64 %i, 1
  %more = icmp ult i64 %next, %count
  br i1 %more, label %loop, label %done

done:
  ret ptr %node
}

define internal i64 @total(ptr %list) noinline {
entry:
  br label %loop

loop:
  %at = phi ptr [ %list, %entry ], [ %rest, %step ]
  %sum = phi i64 [ 0, %entry ], [ %added, %step ]
  %end = icmp eq ptr %at, null
  br i1 %end, label %done, label %step

step:
  %value_at = getelementptr %node, ptr %at, i32 0, i32 1
  %value = load i64, ptr %value_at
  %added = add i64 %sum, %value
  %rest = load ptr, ptr %at
  br label %loop

done:
  ret i64 %sum
}

define internal void @count_call() {
  %before = call ptr @$ghul_host_thread_state()
  %none = icmp eq ptr %before, null
  br i1 %none, label %first, label %again

first:
  %made = call ptr @$ghul_alloc_atomic(i64 8)
  store i64 1, ptr %made
  call void @$ghul_host_thread_set_state(ptr %made)
  ret void

again:
  %count = load i64, ptr %before
  %next = add i64 %count, 1
  store i64 %next, ptr %before
  ret void
}

define i64 @churn(i64 %count) {
  %entered = call i32 @$ghul_foreign_enter()
  call void @count_call()
  %list = call ptr @build(i64 %count)
  %sum = call i64 @total(ptr %list)
  call void @$ghul_foreign_leave(i32 %entered)
  ret i64 %sum
}

define i64 @calls() {
  %entered = call i32 @$ghul_foreign_enter()
  %state = call ptr @$ghul_host_thread_state()
  %count = load i64, ptr %state
  call void @$ghul_foreign_leave(i32 %entered)
  ret i64 %count
}

; Calls back into foreign code, which may call in again.
define void @nest(ptr %callback) {
  %entered = call i32 @$ghul_foreign_enter()
  %list = call ptr @build(i64 100)
  call void %callback()
  %sum = call i64 @total(ptr %list)
  %right = icmp eq i64 %sum, 4950
  br i1 %right, label %done, label %wrong

wrong:
  call void @llvm.trap()
  unreachable

done:
  call void @$ghul_foreign_leave(i32 %entered)
  ret void
}

declare void @llvm.trap()

; Allocates, as a core library's does, so it needs a thread the collector knows.
define void @$ghul_exit_sweep() {
  %list = call ptr @build(i64 100000)
  call void @say(ptr @swept, i32 1)
  ret void
}
