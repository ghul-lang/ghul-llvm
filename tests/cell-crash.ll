; A cell that takes the process down with a signal nothing can catch.

declare i32 @raise(i32)

define i32 @"$ghul_entry"() {
  %ignored = call i32 @raise(i32 9)
  ret i32 0
}
