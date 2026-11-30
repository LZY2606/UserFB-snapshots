package task_support;
import java.util.concurrent.atomic.AtomicLong;
public final class Check {
  static final AtomicLong n = new AtomicLong();
  public static void check(boolean ok, String message) {
    n.incrementAndGet(); if(!ok) throw new AssertionError(message);
  }
}
