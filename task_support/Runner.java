package task_support;
public final class Runner {
  public static void main(String[] args) throws Exception {
    Class<?> c = Class.forName("org.jcodec.codecs.prores.Prores4444Test");
    for(String g: new String[]{"color", "alpha", "boundaries"}) {
      long before=Check.n.get(); c.getMethod(g).invoke(null);
      long n=Check.n.get()-before;
      if(n==0) throw new AssertionError("no checks: "+g);
      System.out.println("GROUP "+g+" checks="+n+" COMPLETE");
    }
    System.out.println("TARGET_COMPLETE");
  }
}
