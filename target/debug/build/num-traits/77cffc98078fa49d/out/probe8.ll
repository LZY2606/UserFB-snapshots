; ModuleID = 'probe8.843a56d0822fae0b-cgu.0'
source_filename = "probe8.843a56d0822fae0b-cgu.0"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx11.0.0"

; probe8::probe
; Function Attrs: uwtable
define void @_RNvCsblQrNmMCSmd_6probe85probe() unnamed_addr #0 !guid !4 {
start:
  %0 = alloca [8 x i8], align 8
  %_1 = alloca [8 x i8], align 1
; call <f64>::to_ne_bytes
  %1 = call i64 @_RNvMNtCsaHfKWZq67oM_4core3f64d11to_ne_bytesCsblQrNmMCSmd_6probe8(double 3.140000e+00)
  store i64 %1, ptr %0, align 8
  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %_1, ptr align 8 %0, i64 8, i1 false)
  ret void
}

; <f64>::to_ne_bytes
; Function Attrs: inlinehint uwtable
define internal i64 @_RNvMNtCsaHfKWZq67oM_4core3f64d11to_ne_bytesCsblQrNmMCSmd_6probe8(double %self) unnamed_addr #1 !guid !5 {
start:
  %_0 = alloca [8 x i8], align 1
  store double %self, ptr %_0, align 1
  %0 = load i64, ptr %_0, align 1
  ret i64 %0
}

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i64(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i64, i1 immarg) #2

attributes #0 = { uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }
attributes #1 = { inlinehint uwtable "frame-pointer"="non-leaf" "probe-stack"="inline-asm" "target-cpu"="apple-m1" }
attributes #2 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }

!llvm.module.flags = !{!0, !1, !2}
!llvm.ident = !{!3}

!0 = !{i32 8, !"PIC Level", i32 2}
!1 = !{i32 7, !"uwtable", i32 2}
!2 = !{i32 7, !"frame-pointer", i32 1}
!3 = !{!"rustc version 1.100.1 (20ddd0171 2026-11-25)"}
!4 = !{i64 -33688706511136455}
!5 = !{i64 -3460815832238458969}
