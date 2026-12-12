; ModuleID = 'probe7.35e450db1d1f9cbc-cgu.0'
source_filename = "probe7.35e450db1d1f9cbc-cgu.0"
target datalayout = "e-m:o-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-n32:64-S128-Fn32"
target triple = "arm64-apple-macosx11.0.0"

; probe7::probe
; Function Attrs: uwtable
define void @_RNvCs4CRDrsIMM8a_6probe75probe() unnamed_addr #0 !guid !4 {
start:
  %0 = alloca [4 x i8], align 4
  %_1 = alloca [4 x i8], align 1
; call <u32>::to_ne_bytes
  %1 = call i32 @_RNvMs6_NtCsaHfKWZq67oM_4core3numm11to_ne_bytesCs4CRDrsIMM8a_6probe7(i32 1)
  store i32 %1, ptr %0, align 4
  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %_1, ptr align 4 %0, i64 4, i1 false)
  ret void
}

; <u32>::to_ne_bytes
; Function Attrs: inlinehint uwtable
define internal i32 @_RNvMs6_NtCsaHfKWZq67oM_4core3numm11to_ne_bytesCs4CRDrsIMM8a_6probe7(i32 %self) unnamed_addr #1 !guid !5 {
start:
  %_0 = alloca [4 x i8], align 1
  store i32 %self, ptr %_0, align 1
  %0 = load i32, ptr %_0, align 1
  ret i32 %0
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
!4 = !{i64 3639514548505575458}
!5 = !{i64 -6363814390603580896}
