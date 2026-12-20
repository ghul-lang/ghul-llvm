; The foreign side of foreign.ll, as C would be: `run` calls `churn` 2000 times
; on the calling thread, then on eight threads at once that pthread_create
; started and that block every signal, three times over, so that threads end and
; new ones take their place. It answers 0 if every call was right.
;
; With `leave` set, it instead ends the program with status 5 from a thread.

declare i64 @churn(i64)
declare i64 @calls()
declare void @nest(ptr)
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @pthread_join(i64, ptr)
declare i32 @pthread_sigmask(i32, ptr, ptr)
declare i32 @sigfillset(ptr)
declare void @exit(i32) noreturn

@wrong = internal global i32 0

define internal void @expect(i64 %actual, i64 %expected) {
  %right = icmp eq i64 %actual, %expected
  br i1 %right, label %done, label %bad

bad:
  store atomic i32 1, ptr @wrong monotonic, align 4
  ret void

done:
  ret void
}

define internal void @inner() {
  %sum = call i64 @churn(i64 1000)
  call void @expect(i64 %sum, i64 499500)
  ret void
}

define internal void @work() {
entry:
  br label %loop

loop:
  %i = phi i32 [ 0, %entry ], [ %next, %loop ]
  %sum = call i64 @churn(i64 200)
  call void @expect(i64 %sum, i64 19900)
  %next = add i32 %i, 1
  %more = icmp ult i32 %next, 2000
  br i1 %more, label %loop, label %done

done:
  ; What a thread keeps lasts from one call to the next.
  %calls = call i64 @calls()
  call void @expect(i64 %calls, i64 2000)
  call void @nest(ptr @inner)
  ret void
}

define internal ptr @thread(ptr %unused) {
  %all = alloca [16 x i64]
  call i32 @sigfillset(ptr %all)
  call i32 @pthread_sigmask(i32 0, ptr %all, ptr null)
  call void @work()
  ret ptr null
}

define internal ptr @leaver(ptr %unused) {
  call void @inner()
  call void @exit(i32 5)
  unreachable
}

define internal void @eight() {
entry:
  %threads = alloca [8 x i64]
  br label %start

start:
  %i = phi i64 [ 0, %entry ], [ %next, %start ]
  %at = getelementptr [8 x i64], ptr %threads, i64 0, i64 %i
  %failed = call i32 @pthread_create(ptr %at, ptr null, ptr @thread, ptr null)
  %failed_wide = zext i32 %failed to i64
  call void @expect(i64 %failed_wide, i64 0)
  %next = add i64 %i, 1
  %more = icmp ult i64 %next, 8
  br i1 %more, label %start, label %join

join:
  %j = phi i64 [ 0, %start ], [ %after, %join ]
  %joined_at = getelementptr [8 x i64], ptr %threads, i64 0, i64 %j
  %joined = load i64, ptr %joined_at
  call i32 @pthread_join(i64 %joined, ptr null)
  %after = add i64 %j, 1
  %left = icmp ult i64 %after, 8
  br i1 %left, label %join, label %done

done:
  ret void
}

define i32 @run(i1 %leave) {
  br i1 %leave, label %leaving, label %working

leaving:
  %thread = alloca i64
  call i32 @pthread_create(ptr %thread, ptr null, ptr @leaver, ptr null)
  %started = load i64, ptr %thread
  call i32 @pthread_join(i64 %started, ptr null)
  ret i32 1

working:
  call void @work()
  call void @eight()
  call void @eight()
  call void @eight()
  %result = load atomic i32, ptr @wrong monotonic, align 4
  ret i32 %result
}
