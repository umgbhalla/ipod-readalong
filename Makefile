.PHONY: test core-test host-test mock mock-selftest app emulator clean

test: core-test host-test

core-test:
	$(MAKE) -C core test

host-test:
	python3 -m unittest discover -s host/tests -v

mock:
	$(MAKE) -C mock

mock-selftest: mock
	SDL_VIDEODRIVER=dummy ./mock/build/readalong-mock --selftest \
	  --package "$(CURDIR)/fixture/dist/the-lantern-keeper" \
	  --evidence-dir "$(CURDIR)/mock/evidence"

app:
	./app/build_nanoapp.sh

emulator:
	./emulator-bootstrap/run_demo.sh "$(CURDIR)/fixture/dist/the-lantern-keeper"

clean:
	$(MAKE) -C core clean
	$(MAKE) -C mock clean
