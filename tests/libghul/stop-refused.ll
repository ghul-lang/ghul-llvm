; Marked functions that ghul-llvm refuses: one that allocates in a function it
; calls, one that calls through a pointer, one that throws, and two with a
; check inside a try.

declare ptr @$ghul_alloc_atomic(i64)
declare void @$ghul_throw(ptr)
declare void @$ghul_check_failing(ptr)
declare void @$ghul_throw_null_reference()
declare i32 @$ghul_personality(...)

@hook = global ptr null

define void @helper() noinline {
  %object = call ptr @$ghul_alloc_atomic(i64 16)
  store ptr %object, ptr @hook
  ret void
}

define void @between() noinline {
  call void @helper()
  ret void
}

define void @allocates() "ghul-no-allocate" {
  call void @between()
  ret void
}

define void @calls_pointer() "ghul-no-allocate" {
  %action = load ptr, ptr @hook
  call void %action()
  ret void
}

define void @throws() "ghul-no-allocate" {
  %exception = load ptr, ptr @hook
  call void @$ghul_throw(ptr %exception)
  unreachable
}

define void @catches() "ghul-no-allocate" personality ptr @$ghul_personality {
  invoke void @$ghul_throw_null_reference() to label %impossible unwind label %pad
impossible:
  unreachable
pad:
  %landed = landingpad { ptr, i32 } catch ptr null
  store ptr null, ptr @hook
  ret void
}

define void @catches_assertion() "ghul-no-allocate" personality ptr @$ghul_personality {
  call void @$ghul_check_failing(ptr @hook)
  %exception = load ptr, ptr @hook
  invoke void @$ghul_throw(ptr %exception) to label %impossible unwind label %pad
impossible:
  unreachable
pad:
  %landed = landingpad { ptr, i32 } catch ptr null
  store ptr null, ptr @hook
  ret void
}

define i32 @$ghul_entry() {
  call void @allocates()
  ret i32 0
}
