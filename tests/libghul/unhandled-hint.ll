; Throws an exception nothing catches, in a program that defines the text
; libghul writes after a backtrace with no files or lines.

declare void @say(ptr, i32)
declare void @$ghul_throw(ptr)

@$ghul_backtrace_hint = constant [13 x i8] c"   (a hint)\0A\00"
@description = private constant [45 x i8] c"Unhandled exception. Test.Failure: it broke\0A\00"
@exception = private constant i8 0

define void @$ghul_report_unhandled(ptr %exception) {
  call void @say(ptr @description, i32 2)
  ret void
}

define internal void @Test.thrower() noinline {
  call void @$ghul_throw(ptr @exception)
  unreachable
}

define i32 @$ghul_entry() {
  call void @Test.thrower()
  unreachable
}
