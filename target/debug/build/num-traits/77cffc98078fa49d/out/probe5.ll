; ModuleID = 'probe5.b7ceca0fd7900d71-cgu.0'
source_filename = "probe5.b7ceca0fd7900d71-cgu.0"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx11.0.0"

; probe5::probe
; Function Attrs: uwtable
define void @_RNvCsfMp4HSkQbUj_6probe55probe() unnamed_addr #0 !guid !4 {
start:
; call <f64>::copysign
  %_1 = call double @_RNvMNtCsaHfKWZq67oM_4core3f64d8copysignCsfMp4HSkQbUj_6probe5(double 1.000000e+00, double -1.000000e+00)
  ret void
}

; <f64>::copysign
; Function Attrs: inlinehint uwtable
define internal double @_RNvMNtCsaHfKWZq67oM_4core3f64d8copysignCsfMp4HSkQbUj_6probe5(double %self, double %sign) unnamed_addr #1 !guid !5 {
start:
  %_0 = call double @llvm.copysign.f64(double %self, double %sign)
  ret double %_0
}

; Function Attrs: nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none)
declare double @llvm.copysign.f64(double, double) #2

attributes #0 = { uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }
attributes #1 = { inlinehint uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }
attributes #2 = { nocallback nocreateundeforpoison nofree nosync nounwind speculatable willreturn memory(none) }

!llvm.module.flags = !{!0, !1, !2}
!llvm.ident = !{!3}

!0 = !{i32 8, !"PIC Level", i32 2}
!1 = !{i32 7, !"uwtable", i32 2}
!2 = !{i32 7, !"frame-pointer", i32 1}
!3 = !{!"rustc version 1.100.1 (20ddd0171 2026-11-25)"}
!4 = !{i64 -4875310819928747011}
!5 = !{i64 7762911286019242263}
