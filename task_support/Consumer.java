import be.tarsos.dsp.*;
import be.tarsos.dsp.io.*;
import java.io.*;
import java.util.*;

public class Consumer {
  static class Input extends ByteArrayInputStream {
    boolean closed;
    Input(byte[] bytes) { super(bytes); }
    @Override public synchronized int read() {
      if (closed) throw new IllegalStateException("input was closed");
      return super.read();
    }
    @Override public synchronized int read(byte[] bytes,int off,int n) {
      if (closed) throw new IllegalStateException("input was closed");
      return super.read(bytes,off,Math.min(n,3));
    }
    @Override public void close() { closed=true; }
  }
  static void span(FrameSpan have,FrameSpan want) { assert want.equals(have):have; }

  public static void main(String[] args) {
    byte[] bytes=new byte[26];
    for(int i=0;i<13;i++) bytes[2*i]=(byte)(32+i);
    var fmt=new TarsosDSPAudioFormat(8000,16,1,true,false);
    Input input=new Input(bytes);
    var d=new AudioDispatcher(new UniversalAudioInputStream(input,fmt),4,2);
    var out=new ArrayList<FrameSpan>();
    var samples=new ArrayList<float[]>();
    int[] finishes={0};
    d.setZeroPadFirstBuffer(true);
    d.setZeroPadLastBuffer(true);
    d.setFrameRange(3,8);
    d.addAudioProcessor(new AudioProcessor(){
       public boolean process(AudioEvent e){out.add(e.getFrameSpan());samples.add(e.getFloatBuffer().clone());return true;}
       public void processingFinished(){finishes[0]++;}
    });
    d.run();
    assert out.size()==3 : out;
    span(out.get(0),new FrameSpan(1,3,5,3,5));
    span(out.get(1),new FrameSpan(3,3,7,5,7));
    span(out.get(2),new FrameSpan(5,5,8,7,8));
    assert samples.get(0)[0]==0 && samples.get(0)[1]==0;
    assert samples.get(2)[0]==samples.get(1)[2] && samples.get(2)[3]==0;
    assert finishes[0]==1 && !input.closed;
    assert input.read()==40;
    var cropped=new Input(bytes);
    var empty=new AudioDispatcher(new UniversalAudioInputStream(cropped,fmt),4,2);
    int[] done={0};
    empty.setFrameRange(2,2);
    empty.addAudioProcessor(new AudioProcessor(){
       public boolean process(AudioEvent e){throw new AssertionError("no frames in a zero-length selection");}
       public void processingFinished(){done[0]++;}
    });
    empty.run();
    assert done[0]==1&&!cropped.closed;
    System.out.println("AUDIO_WINDOW_OK padded=1 short_reads=1 input_open=1 empty=1");
  }
}
