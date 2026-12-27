; Throws an exception nothing catches, through functions named as the compiler
; names those outside every namespace, closures, accessors and operators.

declare void @say(ptr, i32)
declare void @$ghul_throw(ptr)

@description = private constant [45 x i8] c"Unhandled exception. Test.Failure: it broke\0A\00"
@exception = private constant i8 0

define void @$ghul_report_unhandled(ptr %exception) {
  call void @say(ptr @description, i32 2)
  ret void
}

define internal void @"Test.$"() noinline {
  call void @$ghul_throw(ptr @exception)
  unreachable
}

define internal void @"Thing.$get_size"() noinline {
  call void @"Test.$"()
  unreachable
}

define internal void @"$global.run.$closure.1"() noinline {
  call void @"Thing.$get_size"()
  unreachable
}

define internal void @"Box.get_level"() noinline {
  call void @"$global.run.$closure.1"()
  unreachable
}

define internal void @"Box.$set_level[int]"() noinline {
  call void @"Box.get_level"()
  unreachable
}

define internal void @"Box.set_Item[int]"() noinline {
  call void @"Box.$set_level[int]"()
  unreachable
}

define internal void @"List.get_Item"() noinline {
  call void @"Box.set_Item[int]"()
  unreachable
}

define internal void @"List.get_Items"() noinline {
  call void @"List.get_Item"()
  unreachable
}

define internal void @"List.$get_Item.$closure.2"() noinline {
  call void @"List.get_Items"()
  unreachable
}

define internal void @"$global.generic[string]"() noinline {
  call void @"List.$get_Item.$closure.2"()
  unreachable
}

define internal void @"$global.entry"() noinline {
  call void @"$global.generic[string]"()
  unreachable
}

define i32 @$ghul_entry() {
  call void @"$global.entry"()
  unreachable
}
