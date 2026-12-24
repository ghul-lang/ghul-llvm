; What a collector that scans the stack has to find, beside what roots.ll
; checks. Exits with the number of the first check that fails, or 0. Also the
; part of that collector that asks for the stack.

declare ptr @"$ghul_alloc"(i64) "ghul-collects"
declare void @"$ghul_throw"(ptr) noreturn
declare i32 @"$ghul_personality"(...)

declare ptr @"$ghul_root_table"()
declare i64 @"$ghul_root_count"()
declare ptr @"$ghul_stack_low"()

@llvm.used = appending global [2 x ptr] [ptr @"$ghul_root_table", ptr @"$ghul_root_count"]

declare void @scan_from(ptr)
declare i32 @check_registers()
declare i32 @check_stopped_registers()

; Its last call would be a tail call, which gives up the saved registers.
define void @scan_stack() noinline {
  %low = call ptr @"$ghul_stack_low"()
  call void @scan_from(ptr %low)
  ret void
}

define ptr @"$ghul_make_null_reference"() {
  ret ptr null
}

define void @"$ghul_report_unhandled"(ptr %exception) {
  ret void
}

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

; 2: only the address just past an object is held.
define ptr @past(i64 %marker) noinline {
  %object = call ptr @make(i64 %marker)
  %end = getelementptr i8, ptr %object, i64 32
  ret ptr %end
}

define i1 @check_past() noinline {
  %end = call ptr @past(i64 20)
  call void @churn()
  %at = getelementptr i8, ptr %end, i64 -8
  %found = load i64, ptr %at
  %ok = icmp eq i64 %found, 20
  ret i1 %ok
}

; 3: references in a block of the stack with no fixed size.
define void @fill(ptr %block, i64 %count) noinline {
entry:
  br label %next
next:
  %i = phi i64 [ 0, %entry ], [ %up, %next ]
  %object = call ptr @make(i64 %i)
  %at = getelementptr ptr, ptr %block, i64 %i
  store ptr %object, ptr %at
  %up = add i64 %i, 1
  %more = icmp ult i64 %up, %count
  br i1 %more, label %next, label %done
done:
  ret void
}

define i1 @check_block(i64 %count) noinline {
entry:
  %block = alloca ptr, i64 %count
  call void @fill(ptr %block, i64 %count)
  call void @churn()
  br label %next
next:
  %i = phi i64 [ 0, %entry ], [ %up, %next ]
  %bad = phi i64 [ 0, %entry ], [ %worse, %next ]
  %from = getelementptr ptr, ptr %block, i64 %i
  %object = load ptr, ptr %from
  %at = getelementptr i8, ptr %object, i64 24
  %found = load i64, ptr %at
  %wrong = xor i64 %found, %i
  %worse = or i64 %bad, %wrong
  %up = add i64 %i, 1
  %more = icmp ult i64 %up, %count
  br i1 %more, label %next, label %done
done:
  %ok = icmp eq i64 %worse, 0
  ret i1 %ok
}

; 4: a call that reuses its caller's stack.
define i64 @after(ptr %object, i64 %left) noinline {
entry:
  call void @churn()
  %last = icmp eq i64 %left, 0
  br i1 %last, label %done, label %again
again:
  %less = sub i64 %left, 1
  %answer = musttail call i64 @after(ptr %object, i64 %less)
  ret i64 %answer
done:
  %at = getelementptr i8, ptr %object, i64 24
  %found = load i64, ptr %at
  ret i64 %found
}

define i1 @check_tail() noinline {
  %object = call ptr @make(i64 40)
  %found = call i64 @after(ptr %object, i64 3)
  %ok = icmp eq i64 %found, 40
  ret i1 %ok
}

; 5: two references in one vector register, which no call preserves whole.
define i1 @check_vector() noinline {
  %a = call ptr @make(i64 50)
  %b = call ptr @make(i64 51)
  %one = insertelement <2 x ptr> poison, ptr %a, i64 0
  %two = insertelement <2 x ptr> %one, ptr %b, i64 1
  %held = call <2 x ptr> asm "", "=x,0"(<2 x ptr> %two)
  call void @churn()
  %again = call <2 x ptr> asm "", "=x,0"(<2 x ptr> %held)
  %c = extractelement <2 x ptr> %again, i64 0
  %d = extractelement <2 x ptr> %again, i64 1
  %c_at = getelementptr i8, ptr %c, i64 24
  %d_at = getelementptr i8, ptr %d, i64 24
  %x = load i64, ptr %c_at
  %y = load i64, ptr %d_at
  %x_ok = icmp eq i64 %x, 50
  %y_ok = icmp eq i64 %y, 51
  %ok = and i1 %x_ok, %y_ok
  ret i1 %ok
}

; 6: a loop over the two words after an array's header, which collects before
; it reads each.
define i1 @check_loop(i64 %count) noinline {
entry:
  %object = call ptr @make(i64 60)
  %start = getelementptr i8, ptr %object, i64 16
  store i64 0, ptr %start
  br label %next
next:
  %i = phi i64 [ 0, %entry ], [ %up, %next ]
  %sum = phi i64 [ 0, %entry ], [ %total, %next ]
  call void @churn()
  %at = getelementptr inbounds i64, ptr %start, i64 %i
  %found = load i64, ptr %at
  %total = add i64 %sum, %found
  %up = add nuw nsw i64 %i, 1
  %more = icmp slt i64 %up, %count
  br i1 %more, label %next, label %done
done:
  %ok = icmp eq i64 %total, 60
  ret i1 %ok
}

; Exits with 100 and the number of the register for one of those, or 200 and
; the number for one of a stopped thread.
define i32 @"$ghul_entry"() {
entry:
  %register = call i32 @check_registers()
  %saved = icmp eq i32 %register, 0
  br i1 %saved, label %stopped, label %f1
stopped:
  %interrupted = call i32 @check_stopped_registers()
  %kept = icmp eq i32 %interrupted, 0
  br i1 %kept, label %c2, label %f0
c2:
  %r2 = call i1 @check_past()
  br i1 %r2, label %c3, label %f2
c3:
  %r3 = call i1 @check_block(i64 9)
  br i1 %r3, label %c4, label %f3
c4:
  %r4 = call i1 @check_tail()
  br i1 %r4, label %c5, label %f4
c5:
  %r5 = call i1 @check_vector()
  br i1 %r5, label %c6, label %f5
c6:
  %r6 = call i1 @check_loop(i64 2)
  br i1 %r6, label %good, label %f6
good:
  ret i32 0
f0:
  %lost = add i32 %interrupted, 200
  ret i32 %lost
f1:
  %status = add i32 %register, 100
  ret i32 %status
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
}
