; A cell that starts a second thread, and allocates on both threads across
; forced collections: each thread keeps a block it wrote to on its own
; stack, and checks it is unchanged after every collection. The entry ends
; with 11 when the thread ran to the end and neither thread saw a block
; reclaimed while it held it, and with 1 otherwise. A cell loaded again
; keeps its globals, so it counts from where they stand.
;
; The host runs a thread's body through `$ghul_thread_entry`, which a cell
; defines: here, an action of null is the allocating body, and any other
; action is a body that never ends, for a checkpoint to refuse.

@finished = global i64 0
@damaged = global i64 0

declare ptr @GC_malloc(i64)
declare void @GC_gcollect()
declare ptr @"$ghul_host_thread_start"(ptr, i64)
declare void @"$ghul_host_thread_join"(ptr)
declare i32 @usleep(i32)

define internal void @churn(i64 %rounds) {
entry:
  br label %round

round:
  %i = phi i64 [ 0, %entry ], [ %next, %checked ]
  %held = call ptr @GC_malloc(i64 64)
  store i64 %i, ptr %held
  br label %fill

fill:
  %j = phi i64 [ 0, %round ], [ %j.next, %fill ]
  %garbage = call ptr @GC_malloc(i64 64)
  store i64 -1, ptr %garbage
  %j.next = add i64 %j, 1
  %filled = icmp eq i64 %j.next, 200
  br i1 %filled, label %collect, label %fill

collect:
  call void @GC_gcollect()
  %seen = load volatile i64, ptr %held
  %intact = icmp eq i64 %seen, %i
  br i1 %intact, label %checked, label %bad

bad:
  atomicrmw add ptr @damaged, i64 1 seq_cst
  br label %checked

checked:
  %next = add i64 %i, 1
  %done = icmp eq i64 %next, %rounds
  br i1 %done, label %out, label %round

out:
  ret void
}

define void @"$ghul_thread_entry"(ptr %action) {
entry:
  %forever = icmp ne ptr %action, null
  br i1 %forever, label %spin, label %work

spin:
  call i32 @usleep(i32 100000)
  br label %spin

work:
  call void @churn(i64 50)
  atomicrmw add ptr @finished, i64 1 seq_cst
  ret void
}

define i32 @"$ghul_entry"() {
  %before = load i64, ptr @finished
  %damaged.before = load i64, ptr @damaged
  %thread = call ptr @"$ghul_host_thread_start"(ptr null, i64 0)
  call void @churn(i64 50)
  call void @"$ghul_host_thread_join"(ptr %thread)
  %finished = load i64, ptr @finished
  %damaged = load i64, ptr @damaged
  %expected = add i64 %before, 1
  %ran = icmp eq i64 %finished, %expected
  %clean = icmp eq i64 %damaged, %damaged.before
  %ok = and i1 %ran, %clean
  %status = select i1 %ok, i32 11, i32 1
  ret i32 %status
}
