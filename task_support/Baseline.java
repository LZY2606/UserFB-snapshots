import be.tarsos.dsp.*;
import be.tarsos.dsp.io.*;
import java.io.*;
import java.util.*;
public class Baseline {
    public static void main(String[] args) {
        byte[] bytes = new byte[20];
        for (int i=0;i<10;i++) bytes[2*i]=(byte)(10+i*2);
        var fmt=new TarsosDSPAudioFormat(8000,16,1,true,false);
        var dispatcher=new AudioDispatcher(new UniversalAudioInputStream(new ByteArrayInputStream(bytes),fmt),4,2);
        var list=new ArrayList<Integer>();
        var sizes=new ArrayList<Integer>();
        dispatcher.addAudioProcessor(new AudioProcessor(){
           public boolean process(AudioEvent event){
              list.add(event.getOverlap());
              sizes.add(event.getFloatBuffer().length);
              return true;
           }
           public void processingFinished(){}
        });
        dispatcher.run();
        assert list.size()==4 && list.get(0)==0 && list.get(1)==2;
        assert sizes.stream().allMatch(n->n==4);
        System.out.printf("TARSOS_BASELINE windows=%d realFrames=%d secondOverlap=%d%n",list.size(),bytes.length/2,list.get(1));
    }
}
