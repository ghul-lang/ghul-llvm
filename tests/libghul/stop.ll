; Checks that fail in code that must not allocate, which stop the program
; rather than throw. The number of arguments chooses which: none runs the
; ones that throw, from the same functions, and exits with 0.

declare ptr @$ghul_alloc_atomic(i64)
declare void @$ghul_throw(ptr)
declare void @$ghul_check_failing(ptr)
declare void @$ghul_throw_null_reference()
declare ptr @$ghul_caught(ptr)
declare i32 @$ghul_personality(...)
declare i32 @atoi(ptr)
declare ptr @getenv(ptr)

@null_reference = constant i64 7
@nothing = global ptr null
@zero = global i32 0
@which = private constant [5 x i8] c"STOP\00"
@message = private constant [32 x i8] c"Assertion failed: caf\C3\A9 is open\00"

define ptr @$ghul_make_null_reference() {
  ret ptr @null_reference
}

define internal void @throw_division() cold noreturn noinline "ghul-check-failed"="Division by zero." {
  %exception = call ptr @$ghul_alloc_atomic(i64 8)
  call void @$ghul_throw(ptr %exception)
  unreachable
}

; Fails with a message it allocates.
define internal i32 @assertion(i32 %value) noinline {
  %holds = icmp ne i32 %value, 0
  br i1 %holds, label %good, label %failed
failed:
  call void @$ghul_check_failing(ptr @message)
  %exception = call ptr @$ghul_alloc_atomic(i64 8)
  store i32 %value, ptr %exception
  call void @$ghul_throw(ptr %exception)
  unreachable
good:
  ret i32 %value
}

; Ordinary functions, which throw where ordinary code calls them.
define internal i32 @divide(i32 %a, i32 %b) noinline {
  %is_zero = icmp eq i32 %b, 0
  br i1 %is_zero, label %bad, label %good
bad:
  call void @throw_division()
  unreachable
good:
  %result = sdiv i32 %a, %b
  ret i32 %result
}

define internal i32 @through(i32 %a, i32 %b) noinline {
  %result = call i32 @divide(i32 %a, i32 %b)
  %more = add i32 %result, 1
  ret i32 %more
}

define i32 @marked(i32 %which) "ghul-no-allocate" {
entry:
  %nothing = load ptr, ptr @nothing
  %zero = load i32, ptr @zero
  switch i32 %which, label %fine [
    i32 1, label %division
    i32 2, label %assertion
    i32 3, label %tested
    i32 4, label %untested
  ]

division:
  %quotient = call i32 @through(i32 1, i32 %zero)
  %after = add i32 %quotient, 1
  ret i32 %after

assertion:
  %asserted = call i32 @assertion(i32 %zero)
  ret i32 %asserted

tested:
  %is_null = icmp eq ptr %nothing, null
  br i1 %is_null, label %null, label %not_null, !make.implicit !0

null:
  call void @$ghul_throw_null_reference()
  unreachable

not_null:
  %tested_at = getelementptr i8, ptr %nothing, i64 8
  %tested_value = load i32, ptr %tested_at
  ret i32 %tested_value

untested:
  %value = load volatile i32, ptr %nothing
  ret i32 %value

fine:
  ret i32 0
}

define i32 @$ghul_entry() personality ptr @$ghul_personality {
entry:
  %text = call ptr @getenv(ptr @which)
  %unset = icmp eq ptr %text, null
  br i1 %unset, label %ordinary, label %stop

stop:
  %which = call i32 @atoi(ptr %text)
  %unused = call i32 @marked(i32 %which)
  ret i32 %unused

ordinary:
  %zero = load i32, ptr @zero
  %result = invoke i32 @through(i32 1, i32 %zero) to label %wrong unwind label %pad

pad:
  %landed = landingpad { ptr, i32 } catch ptr null
  %again = load i32, ptr @zero
  %asserted = invoke i32 @assertion(i32 %again) to label %wrong unwind label %second_pad

second_pad:
  %second_landed = landingpad { ptr, i32 } catch ptr null
  ret i32 0

wrong:
  ret i32 1
}

define void @$ghul_report_unhandled(ptr %exception) {
  ret void
}

!0 = !{}
