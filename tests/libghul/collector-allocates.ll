; A collector that allocates, through a function that is not marked as part of
; it, and one that calls through a pointer. ghul-llvm refuses both.

declare ptr @"$ghul_alloc_atomic"(i64)

@hook = global ptr null

define void @helper() noinline {
  %object = call ptr @"$ghul_alloc_atomic"(i64 16)
  store ptr %object, ptr @hook
  ret void
}

define void @collect() "ghul-no-allocate" "ghul-collects" {
  call void @helper()
  ret void
}

define void @sweep() "ghul-no-allocate" {
  %action = load ptr, ptr @hook
  call void %action()
  ret void
}

define i32 @"$ghul_entry"() {
  call void @collect()
  ret i32 0
}
