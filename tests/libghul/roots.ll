; What a function holds across a call that can collect, in the forms optimised
; code holds it. Each check allocates an object that keeps a marker, has
; everything unreachable overwritten, and reads the marker back. Exits with
; the number of the first check that fails, or 0.

declare ptr @"$ghul_alloc"(i64) nofree nounwind allockind("alloc,uninitialized") allocsize(0) "alloc-family"="ghul_gc" "ghul-collects"
declare void @"$ghul_throw"(ptr) noreturn
declare i32 @"$ghul_personality"(...)
declare void @"$ghul_host_flush"(i32)
declare i64 @call_back(ptr, ptr)

declare ptr @"$ghul_root_table"()
declare i64 @"$ghul_root_count"()
declare ptr @"$ghul_root_frame"()

@llvm.used = appending global [3 x ptr] [ptr @"$ghul_root_table", ptr @"$ghul_root_count", ptr @"$ghul_root_frame"]

@global = global ptr null
@null = global ptr null

define ptr @make(i64 %marker) noinline {
  %object = call ptr @"$ghul_alloc"(i64 32)
  %at = getelementptr i8, ptr %object, i64 24
  store i64 %marker, ptr %at
  ret ptr %object
}

define void @churn() noinline {
  %a = call ptr @make(i64 1)
  %b = call ptr @make(i64 2)
  ret void
}

define i1 @holds(ptr %object, i64 %marker) noinline {
  %at = getelementptr i8, ptr %object, i64 24
  %found = load i64, ptr %at
  %same = icmp eq i64 %found, %marker
  ret i1 %same
}

define ptr @"$ghul_make_null_reference"() {
  %exception = call ptr @make(i64 77)
  ret ptr %exception
}

define void @"$ghul_report_unhandled"(ptr %exception) {
  ret void
}

; 1: a value, and one only a global holds.
define i1 @check_value() noinline {
  %object = call ptr @make(i64 10)
  %other = call ptr @make(i64 11)
  store ptr %other, ptr @global
  call void @churn()
  %a = call i1 @holds(ptr %object, i64 10)
  %kept = load ptr, ptr @global
  %b = call i1 @holds(ptr %kept, i64 11)
  %ok = and i1 %a, %b
  ret i1 %ok
}

; 2: only an address past the end of the object, from a loop.
define i1 @check_past_end(i32 %count) noinline {
entry:
  %object = call ptr @make(i64 20)
  %start = getelementptr i8, ptr %object, i64 8
  br label %loop

loop:
  %at = phi ptr [ %start, %entry ], [ %next, %loop ]
  %i = phi i32 [ 0, %entry ], [ %following, %loop ]
  %next = getelementptr i8, ptr %at, i64 8
  %following = add i32 %i, 1
  call void @churn()
  %more = icmp slt i32 %following, %count
  br i1 %more, label %loop, label %done

done:
  %last = getelementptr i8, ptr %at, i64 -8
  %found = load i64, ptr %last
  %ok = icmp eq i64 %found, 20
  ret i1 %ok
}

; 3: one of two addresses, the one taken past the end of its object. The
; object is held across no other call, so nothing else has recorded it.
define i1 @check_select(i1 %which) noinline {
  %a = call ptr @make(i64 30)
  %a_end = getelementptr i8, ptr %a, i64 32
  %b_end = load ptr, ptr @null
  %end = select i1 %which, ptr %a_end, ptr %b_end
  call void @churn()
  %last = getelementptr i8, ptr %end, i64 -8
  %found = load i64, ptr %last
  %ok = icmp eq i64 %found, 30
  ret i1 %ok
}

; 4: a struct with a reference in it, copied as one wide integer, and as one word.
define i1 @check_integers(ptr %from, ptr %to) noinline {
  %pair = load i128, ptr %from
  %word_at = getelementptr i8, ptr %from, i64 16
  %word = load i64, ptr %word_at
  store i128 0, ptr %from
  store i64 0, ptr %word_at
  call void @churn()
  store i128 %pair, ptr %to
  %to_word = getelementptr i8, ptr %to, i64 16
  store i64 %word, ptr %to_word
  %first = load ptr, ptr %to
  %second = load ptr, ptr %to_word
  %a = call i1 @holds(ptr %first, i64 40)
  %b = call i1 @holds(ptr %second, i64 41)
  %ok = and i1 %a, %b
  ret i1 %ok
}

define i1 @check_copies() noinline {
  %from = call ptr @"$ghul_alloc"(i64 24)
  %to = call ptr @"$ghul_alloc"(i64 24)
  %first = call ptr @make(i64 40)
  store ptr %first, ptr %from
  %second = call ptr @make(i64 41)
  %word_at = getelementptr i8, ptr %from, i64 16
  store ptr %second, ptr %word_at
  %ok = call i1 @check_integers(ptr %from, ptr %to)
  ret i1 %ok
}

; 5: a struct on the stack, passed by address.
define void @fill(ptr %struct) noinline {
  %object = call ptr @make(i64 50)
  %at = getelementptr { i64, ptr }, ptr %struct, i32 0, i32 1
  store ptr %object, ptr %at
  ret void
}

define i1 @check_stack() noinline {
  %struct = alloca [16 x i8], align 8
  call void @fill(ptr %struct)
  call void @churn()
  %at = getelementptr i8, ptr %struct, i64 8
  %object = load ptr, ptr %at
  %ok = call i1 @holds(ptr %object, i64 50)
  ret i1 %ok
}

; 6: an exception that passes frames, caught by a function that holds nothing.
define void @throws(i32 %depth) noinline {
entry:
  %held = call ptr @make(i64 60)
  %deeper = icmp sgt i32 %depth, 0
  br i1 %deeper, label %on, label %throw

on:
  %next = sub i32 %depth, 1
  call void @throws(i32 %next)
  call i1 @holds(ptr %held, i64 60)
  ret void

throw:
  %exception = call ptr @make(i64 61)
  call void @"$ghul_throw"(ptr %exception)
  unreachable
}

define void @catches() noinline personality ptr @"$ghul_personality" {
entry:
  invoke void @throws(i32 5) to label %done unwind label %caught

caught:
  %pad = landingpad { ptr, i32 } catch ptr null
  br label %done

done:
  ret void
}

define void @overwrite() noinline {
  %space = alloca [512 x i64]
  call void @fill_words(ptr %space)
  ret void
}

define void @fill_words(ptr %space) noinline {
entry:
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %next, %loop ]
  %at = getelementptr i64, ptr %space, i64 %i
  store volatile i64 81985529216486895, ptr %at
  %next = add i64 %i, 1
  %more = icmp slt i64 %next, 512
  br i1 %more, label %loop, label %done

done:
  ret void
}

; The same, by a function that holds something, and collects before it returns.
define i1 @catches_holding() noinline personality ptr @"$ghul_personality" {
entry:
  %object = call ptr @make(i64 63)
  invoke void @throws(i32 5) to label %missed unwind label %caught

missed:
  ret i1 false

caught:
  %pad = landingpad { ptr, i32 } catch ptr null
  call void @overwrite()
  call void @churn()
  %ok = call i1 @holds(ptr %object, i64 63)
  ret i1 %ok
}

define i1 @check_exception() noinline {
  %object = call ptr @make(i64 62)
  call void @catches()
  call void @overwrite()
  call void @churn()
  %a = call i1 @holds(ptr %object, i64 62)
  %b = call i1 @catches_holding()
  %ok = and i1 %a, %b
  ret i1 %ok
}

; 7: what foreign code was given, while it calls back.
define i1 @check_foreign() noinline {
  %object = call ptr @make(i64 70)
  %found = call i64 @call_back(ptr %object, ptr @churn)
  %ok = icmp eq i64 %found, 70
  ret i1 %ok
}

; 8: a reference held by the caller of a function whose only fault is a read
; through null, and used only where the exception is caught.
define i64 @reads(ptr %object) noinline {
  ; Does not collect, but is not known not to throw, so the handler stays.
  call void @"$ghul_host_flush"(i32 1)
  %at = getelementptr i8, ptr %object, i64 24
  %value = load volatile i64, ptr %at
  ret i64 %value
}

define i1 @check_null() noinline personality ptr @"$ghul_personality" {
entry:
  %object = call ptr @make(i64 80)
  %null = load ptr, ptr @null
  %read = invoke i64 @reads(ptr %null) to label %missed unwind label %caught

missed:
  ret i1 false

caught:
  %pad = landingpad { ptr, i32 } catch ptr null
  %at = getelementptr i8, ptr %object, i64 24
  %found = load i64, ptr %at
  %ok = icmp eq i64 %found, 80
  ret i1 %ok
}

; 9: an address held as an integer past the end of its object, one held with
; its low bits cleared, and one held in two halves.
define i1 @check_computed(i64 %offset) noinline {
  %a = call ptr @make(i64 90)
  %b = call ptr @make(i64 91)
  %c = call ptr @make(i64 92)
  %a_word = ptrtoint ptr %a to i64
  %a_far = add i64 %a_word, %offset
  %b_word = ptrtoint ptr %b to i64
  %b_page = and i64 %b_word, -65536
  %b_rest = and i64 %b_word, 65535
  %b_small = trunc i64 %b_rest to i32
  %c_word = ptrtoint ptr %c to i64
  %c_low = trunc i64 %c_word to i32
  %c_shifted = lshr i64 %c_word, 32
  %c_high = trunc i64 %c_shifted to i32
  call void @churn()
  %a_back = sub i64 %a_far, %offset
  %a_again = inttoptr i64 %a_back to ptr
  %b_wide = zext i32 %b_small to i64
  %b_back = or i64 %b_page, %b_wide
  %b_again = inttoptr i64 %b_back to ptr
  %c_wide_low = zext i32 %c_low to i64
  %c_wide_high = zext i32 %c_high to i64
  %c_up = shl i64 %c_wide_high, 32
  %c_back = or i64 %c_up, %c_wide_low
  %c_again = inttoptr i64 %c_back to ptr
  %x = call i1 @holds(ptr %a_again, i64 90)
  %y = call i1 @holds(ptr %b_again, i64 91)
  %z = call i1 @holds(ptr %c_again, i64 92)
  %xy = and i1 %x, %y
  %ok = and i1 %xy, %z
  ret i1 %ok
}

; 10: a pointer made from an integer, past the end of its object.
define i1 @check_made(i64 %offset) noinline {
  %a = call ptr @make(i64 100)
  %word = ptrtoint ptr %a to i64
  %far = add i64 %word, %offset
  %pointer = inttoptr i64 %far to ptr
  call void @churn()
  %back = sub i64 0, %offset
  %again = getelementptr i8, ptr %pointer, i64 %back
  %ok = call i1 @holds(ptr %again, i64 100)
  ret i1 %ok
}

; 11: an object only one global ever holds, which the optimiser makes a global
; of bytes, holding the only reference to another.
@holder = internal global ptr null

define i1 @check_holder() noinline {
  %holder = load ptr, ptr @holder
  %at = getelementptr i8, ptr %holder, i64 8
  %object = load ptr, ptr %at
  %ok = call i1 @holds(ptr %object, i64 110)
  ret i1 %ok
}

; 12: what a union holds, a reference or a number, read as a number for either.
define i1 @check_union(i1 %which, i32 %number) noinline {
entry:
  %slot = alloca i64
  %object = call ptr @make(i64 120)
  br i1 %which, label %reference, label %join
reference:
  %word = ptrtoint ptr %object to i64
  %half = trunc i64 %word to i32
  br label %join
join:
  %read = phi i32 [ %half, %reference ], [ %number, %entry ]
  call void @churn()
  store i32 %read, ptr %slot
  %again = load i32, ptr %slot
  %same = icmp eq i32 %again, %number
  %held = call i1 @holds(ptr %object, i64 120)
  %ok = and i1 %same, %held
  ret i1 %ok
}

define i32 @"$ghul_entry"() {
entry:
  %holder = call ptr @"$ghul_alloc"(i64 24)
  store ptr %holder, ptr @holder
  %held = call ptr @make(i64 110)
  %holder_at = getelementptr i8, ptr %holder, i64 8
  store ptr %held, ptr %holder_at
  %r1 = call i1 @check_value()
  br i1 %r1, label %c2, label %f1
c2:
  %r2 = call i1 @check_past_end(i32 4)
  br i1 %r2, label %c3, label %f2
c3:
  %r3 = call i1 @check_select(i1 true)
  br i1 %r3, label %c4, label %f3
c4:
  %r4 = call i1 @check_copies()
  br i1 %r4, label %c5, label %f4
c5:
  %r5 = call i1 @check_stack()
  br i1 %r5, label %c6, label %f5
c6:
  %r6 = call i1 @check_exception()
  br i1 %r6, label %c7, label %f6
c7:
  %r7 = call i1 @check_foreign()
  br i1 %r7, label %c8, label %f7
c8:
  %r8 = call i1 @check_null()
  br i1 %r8, label %c9, label %f8
c9:
  %r9 = call i1 @check_computed(i64 1048576)
  br i1 %r9, label %c10, label %f9
c10:
  %r10 = call i1 @check_made(i64 1048576)
  br i1 %r10, label %c11, label %f10
c11:
  %r11 = call i1 @check_holder()
  br i1 %r11, label %c12, label %f11
c12:
  %r12 = call i1 @check_union(i1 false, i32 7)
  br i1 %r12, label %good, label %f12
good:
  ret i32 0
f1:
  ret i32 1
f2:
  ret i32 2
f3:
  ret i32 3
f4:
  ret i32 4
f5:
  ret i32 5
f6:
  ret i32 6
f7:
  ret i32 7
f8:
  ret i32 8
f9:
  ret i32 9
f10:
  ret i32 10
f11:
  ret i32 11
f12:
  ret i32 12
}
