; ModuleID = 'probe1.b9d6a2bf8d584cd9-cgu.0'
source_filename = "probe1.b9d6a2bf8d584cd9-cgu.0"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx11.0.0"

; <f64>::to_int_unchecked::<i32>
; Function Attrs: inlinehint uwtable
define i32 @_RINvMNtCsaHfKWZq67oM_4core3f64d16to_int_uncheckedlECsfXdeTLlTVz1_6probe1(double %self) unnamed_addr #0 !guid !4 {
start:
; call <f64 as core::convert::num::FloatToInt<i32>>::to_int_unchecked
  %_0 = call i32 @_RNvXsu_NtNtCsaHfKWZq67oM_4core7convert3numdINtB5_10FloatToIntlE16to_int_uncheckedCsfXdeTLlTVz1_6probe1(double %self)
  ret i32 %_0
}

; probe1::probe
; Function Attrs: uwtable
define void @_RNvCsfXdeTLlTVz1_6probe15probe() unnamed_addr #1 !guid !5 {
start:
; call <f64>::to_int_unchecked::<i32>
  %_1 = call i32 @_RINvMNtCsaHfKWZq67oM_4core3f64d16to_int_uncheckedlECsfXdeTLlTVz1_6probe1(double 1.000000e+00)
  ret void
}

; <f64 as core::convert::num::FloatToInt<i32>>::to_int_unchecked
; Function Attrs: inlinehint uwtable
define internal i32 @_RNvXsu_NtNtCsaHfKWZq67oM_4core7convert3numdINtB5_10FloatToIntlE16to_int_uncheckedCsfXdeTLlTVz1_6probe1(double %self) unnamed_addr #0 !guid !6 {
start:
  %_0 = fptosi double %self to i32
  ret i32 %_0
}

attributes #0 = { inlinehint uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }
attributes #1 = { uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }

!llvm.module.flags = !{!0, !1, !2}
!llvm.ident = !{!3}

!0 = !{i32 8, !"PIC Level", i32 2}
!1 = !{i32 7, !"uwtable", i32 2}
!2 = !{i32 7, !"frame-pointer", i32 1}
!3 = !{!"rustc version 1.100.1 (20ddd0171 2026-11-25)"}
!4 = !{i64 -5441714868219425006}
!5 = !{i64 -2058641189901550322}
!6 = !{i64 5401089240841365850}
