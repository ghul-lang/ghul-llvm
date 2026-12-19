; Takes over SIGTERM (15), reported on a pipe, writes R, then reads two
; signals from the pipe, writing S for each that is SIGTERM's number and
; exits with 0. Exits with 2 where SIGKILL could be taken over, and 3 where
; SIGTERM could not.

declare void @say(ptr, i32)
declare i1 @$ghul_host_signal_watch(i32, i32)
declare void @$ghul_host_flush(i32)
declare i32 @pipe(ptr)
declare i64 @read(i32, ptr, i64)

@ready = private constant [2 x i8] c"R\00"
@term = private constant [2 x i8] c"S\00"
@other = private constant [2 x i8] c"?\00"

define i32 @$ghul_entry() {
entry:
  %ends = alloca [2 x i32]
  %byte = alloca i8
  %piped = call i32 @pipe(ptr %ends)
  %read_end = load i32, ptr %ends
  %write_slot = getelementptr [2 x i32], ptr %ends, i32 0, i32 1
  %write_end = load i32, ptr %write_slot
  %kill = call i1 @$ghul_host_signal_watch(i32 9, i32 %write_end)
  br i1 %kill, label %wrong, label %watch

watch:
  %watched = call i1 @$ghul_host_signal_watch(i32 15, i32 %write_end)
  br i1 %watched, label %start, label %failed

start:
  call void @say(ptr @ready, i32 1)
  call void @$ghul_host_flush(i32 1)
  br label %loop

loop:
  %count = phi i32 [ 0, %start ], [ %next, %loop ]
  %got = call i64 @read(i32 %read_end, ptr %byte, i64 1)
  %signal = load i8, ptr %byte
  %is_term = icmp eq i8 %signal, 15
  %mark = select i1 %is_term, ptr @term, ptr @other
  call void @say(ptr %mark, i32 1)
  call void @$ghul_host_flush(i32 1)
  %next = add i32 %count, 1
  %done = icmp eq i32 %next, 2
  br i1 %done, label %end, label %loop

end:
  ret i32 0

wrong:
  ret i32 2

failed:
  ret i32 3
}
