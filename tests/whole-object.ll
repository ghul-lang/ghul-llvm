; A program for --emit=whole-obj, whose functions whole-object.c calls: `churn`
; allocates enough for the collector to run, `catches` throws from a deeper frame and
; catches, and `reads` catches the exception a read through null throws.

declare i32 @$ghul_foreign_enter()
declare void @$ghul_foreign_leave(i32)
declare ptr @$ghul_alloc(i64)
declare void @$ghul_throw(ptr)
declare void @$ghul_throw_null_reference()
declare ptr @$ghul_caught(ptr)
declare i32 @$ghul_personality(...)

%node = type { ptr, i64 }
%exception = type { ptr, i32 }

@thrown = internal constant %exception { ptr null, i32 5 }
@null_reference = internal constant %exception { ptr null, i32 7 }

define ptr @$ghul_make_null_reference() {
  ret ptr @null_reference
}

define void @$ghul_exit_sweep() {
  ret void
}

; What the runtime calls in a compiled program, and this one never reaches.
define ptr @$ghul_make_string(ptr %chars, i32 %length) {
  ret ptr null
}

define ptr @$ghul_make_bytes(ptr %bytes, i32 %length) {
  ret ptr null
}

define void @$ghul_report_unhandled(ptr %exception) {
  ret void
}

; Sums a list of 0 to count - 1 built on the collected heap.
define i64 @churn(i64 %count) {
entry:
  %entered = call i32 @$ghul_foreign_enter()
  br label %build

build:
  %i = phi i64 [ 0, %entry ], [ %next, %build ]
  %head = phi ptr [ null, %entry ], [ %made, %build ]
  %made = call ptr @$ghul_alloc(i64 16)
  store ptr %head, ptr %made
  %value_at = getelementptr %node, ptr %made, i32 0, i32 1
  store i64 %i, ptr %value_at
  %next = add i64 %i, 1
  %more = icmp ult i64 %next, %count
  br i1 %more, label %build, label %sum

sum:
  %at = phi ptr [ %made, %build ], [ %rest, %sum ]
  %total = phi i64 [ 0, %build ], [ %added, %sum ]
  %read_at = getelementptr %node, ptr %at, i32 0, i32 1
  %value = load i64, ptr %read_at
  %added = add i64 %total, %value
  %rest = load ptr, ptr %at
  %end = icmp eq ptr %rest, null
  br i1 %end, label %done, label %sum

done:
  call void @$ghul_foreign_leave(i32 %entered)
  ret i64 %added
}

define internal void @deep(i32 %depth) noinline {
  %bottom = icmp eq i32 %depth, 0
  br i1 %bottom, label %throw, label %down

throw:
  call void @$ghul_throw(ptr @thrown)
  unreachable

down:
  %next = sub i32 %depth, 1
  call void @deep(i32 %next)
  ret void
}

; The kind of the exception thrown: 5.
define i32 @catches() personality ptr @$ghul_personality {
entry:
  %entered = call i32 @$ghul_foreign_enter()
  invoke void @deep(i32 50) to label %impossible unwind label %pad

impossible:
  unreachable

pad:
  %landed = landingpad { ptr, i32 } catch ptr null
  %header = extractvalue { ptr, i32 } %landed, 0
  %caught = call ptr @$ghul_caught(ptr %header)
  %kind_at = getelementptr %exception, ptr %caught, i32 0, i32 1
  %kind = load i32, ptr %kind_at
  call void @$ghul_foreign_leave(i32 %entered)
  ret i32 %kind
}

; What is at `p`, or the kind of the exception thrown where it is null: 7.
define i32 @reads(ptr %p) personality ptr @$ghul_personality {
entry:
  %entered = call i32 @$ghul_foreign_enter()
  %null = icmp eq ptr %p, null
  br i1 %null, label %is_null, label %not_null, !make.implicit !0

is_null:
  invoke void @$ghul_throw_null_reference() to label %impossible unwind label %pad

impossible:
  unreachable

not_null:
  %value = load i32, ptr %p
  call void @$ghul_foreign_leave(i32 %entered)
  ret i32 %value

pad:
  %landed = landingpad { ptr, i32 } catch ptr null
  %header = extractvalue { ptr, i32 } %landed, 0
  %caught = call ptr @$ghul_caught(ptr %header)
  %kind_at = getelementptr %exception, ptr %caught, i32 0, i32 1
  %kind = load i32, ptr %kind_at
  call void @$ghul_foreign_leave(i32 %entered)
  ret i32 %kind
}

!0 = !{}
