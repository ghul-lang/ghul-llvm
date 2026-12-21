; A cell that ends the process with status 3.

declare void @exit(i32)

define i32 @"$ghul_entry"() {
  call void @exit(i32 3)
  unreachable
}
