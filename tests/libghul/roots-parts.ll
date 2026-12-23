; A function that chooses between halves of two addresses before a collection,
; and puts the address together after it. ghul-llvm refuses it, since nothing
; the function holds shows which object the half is part of.

declare ptr @"$ghul_alloc"(i64)

define ptr @choose(i1 %which, ptr %a, ptr %b, i64 %high) noinline {
entry:
  %a_word = ptrtoint ptr %a to i64
  %b_word = ptrtoint ptr %b to i64
  %a_low = trunc i64 %a_word to i32
  %b_low = trunc i64 %b_word to i32
  br i1 %which, label %left, label %right
left:
  %one = call ptr @"$ghul_alloc"(i64 16)
  br label %join
right:
  %other = call ptr @"$ghul_alloc"(i64 32)
  br label %join
join:
  %low = phi i32 [ %a_low, %left ], [ %b_low, %right ]
  %unused = call ptr @"$ghul_alloc"(i64 16)
  %wide = zext i32 %low to i64
  %whole = or i64 %high, %wide
  %pointer = inttoptr i64 %whole to ptr
  ret ptr %pointer
}

define void @collect() "ghul-no-allocate" "ghul-collects" {
  ret void
}

define i32 @"$ghul_entry"() {
  %a = call ptr @"$ghul_alloc"(i64 16)
  %chosen = call ptr @choose(i1 true, ptr %a, ptr %a, i64 0)
  %null = icmp eq ptr %chosen, null
  %status = zext i1 %null to i32
  ret i32 %status
}
