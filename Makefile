all:
	$(MAKE) -C src

demo:
	$(MAKE) -C examples demo

clean:
	$(MAKE) -C src clean
	$(MAKE) -C examples clean
