; A cell that counts how many times it has run, and ends with the count: a
; checkpoint taken after it, and resumed, gives the count as it was then.

@count = global i32 0

define i32 @"$ghul_entry"() {
  %old = load i32, ptr @count
  %new = add i32 %old, 1
  store i32 %new, ptr @count
  ret i32 %new
}
