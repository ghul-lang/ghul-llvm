; Switches standard input to keys, writing T or t for whether a terminal was
; switched, then waits for each key and reads it, writing W for a wait that
; answered and then the key. At the end of the input writes E and exits
; with 0. A wait that times out exits with 3, which is what reading lines
; would do with a key that has no line ending after it.

declare void @say(ptr, i32)
declare i1 @$ghul_host_stdin_raw(i1)
declare i1 @$ghul_host_stdin_wait(i32)
declare i32 @$ghul_host_stdin_read()

@upper_t = private constant [2 x i8] c"T\00"
@lower_t = private constant [2 x i8] c"t\00"
@upper_w = private constant [2 x i8] c"W\00"
@end_mark = private constant [2 x i8] c"E\00"

define i32 @$ghul_entry() {
entry:
  %key = alloca [2 x i8]
  %terminal = call i1 @$ghul_host_stdin_raw(i1 true)
  %mark = select i1 %terminal, ptr @upper_t, ptr @lower_t
  call void @say(ptr %mark, i32 1)
  br label %loop

loop:
  %waited = call i1 @$ghul_host_stdin_wait(i32 1000)
  br i1 %waited, label %read, label %timed_out

read:
  call void @say(ptr @upper_w, i32 1)
  %unit = call i32 @$ghul_host_stdin_read()
  %done = icmp slt i32 %unit, 0
  br i1 %done, label %end, label %echo

echo:
  %byte = trunc i32 %unit to i8
  store i8 %byte, ptr %key
  %terminator = getelementptr [2 x i8], ptr %key, i32 0, i32 1
  store i8 0, ptr %terminator
  call void @say(ptr %key, i32 1)
  br label %loop

end:
  call void @say(ptr @end_mark, i32 1)
  ret i32 0

timed_out:
  ret i32 3
}
