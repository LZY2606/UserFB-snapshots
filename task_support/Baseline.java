package task_support;
import java.nio.*;
import org.jcodec.codecs.prores.*;
import org.jcodec.common.model.*;
public final class Baseline {
  public static void main(String[] args) {
    int w=64,h=32; int[][] samples=new int[][]{new int[w*h],new int[w*h/2],new int[w*h/2]};
    for(int c=0;c<3;c++) for(int i=0;i<samples[c].length;i++) samples[c][i]=128+c*200+(i%17)*3;
    Picture src=Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w,h,samples,ColorSpace.YUV422,10));
    ByteBuffer buf=ByteBuffer.allocate(w*h*16);
    ByteBuffer data=new ProresEncoder(ProresEncoder.Profile.HQ,false).encodeFrame(src,buf).getData();
    int size=data.remaining();
    if(size<=156 || data.getInt(0)!=size) throw new AssertionError("frame size");
    byte[][] hi=new byte[][]{new byte[w*h],new byte[w*h/2],new byte[w*h/2]};
    byte[][] lo=new byte[][]{new byte[w*h],new byte[w*h/2],new byte[w*h/2]};
    Picture out=new ProresDecoder().decodeFrameHiBD(data.duplicate(),hi,lo);
    if(out.getColor()!=ColorSpace.YUV422) throw new AssertionError("chroma");
    int[][] decoded=out.toPictureHiBD().getData();int max=0;
    for(int c=0;c<3;c++) for(int i=0;i<samples[c].length;i++) max=Math.max(max,Math.abs(samples[c][i]-decoded[c][i]));
    if(max>20) throw new AssertionError("max error "+max);
    System.out.println("PRORES422_BASELINE_OK bytes="+size+" samples="+(w*h*2)+" maxError="+max);
  }
}
