.class public Lcom/la7za/Bridge;
.super Ljava/lang/Object;
.implements Landroid/view/View$OnClickListener;
.implements Ljava/lang/Runnable;

.method public constructor <init>()V
    .registers 1
    invoke-direct {p0}, Ljava/lang/Object;-><init>()V
    return-void
.end method

.method public onClick(Landroid/view/View;)V
    .registers 2
    invoke-virtual {p1}, Landroid/view/View;->getId()I
    move-result v0
    invoke-static {v0}, Lcom/la7za/Bridge;->onNativeClick(I)V
    return-void
.end method

.method public run()V
    .registers 1
    return-void
.end method

.method public static native onNativeClick(I)V
.end method

.method public static native onNativeRun()V
.end method