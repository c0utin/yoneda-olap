VERSION := v1.4.4
URL := https://github.com/duckdb/duckdb/releases/download/$(VERSION)
HEADERS := build/duckdb-1.4.4/src/include
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -fPIC
LIBS := -lroaring -lutf8proc

.PHONY: all test demo benchmark parser verify
all: build/yoneda build/yoneda.duckdb_extension build/duckdb build/vision build/video build/transactions

build/video: src/video.cpp src/terms.hpp Makefile | build
	$(CXX) $(CXXFLAGS) $< -lutf8proc -o $@

build/transactions: tests/transactions.cpp build/libduckdb.so $(HEADERS)/duckdb.hpp Makefile
	$(CXX) -std=c++17 -O1 -Wall -Wextra -isystem $(HEADERS) $< -Lbuild -lduckdb -Wl,-rpath,'$$ORIGIN' -o $@

# Optional dependency parser: build/dependency.so plus build/ewt.udpipe; enable with YONEDA_UDPIPE=$$PWD/build.
build/ud.tgz: | build
	curl -fLsS https://codeload.github.com/ufal/udpipe/tar.gz/refs/tags/v1.3.1 -o $@.tmp
	echo '32c3220585ba0c82a9ebbd63ecaa0d93afb32d277d57b45eedc82398dc77f5dc  $@.tmp' | sha256sum -c
	mv $@.tmp $@

build/ewt.udpipe: | build
	curl -fLsS https://lindat.mff.cuni.cz/repository/xmlui/bitstream/handle/11234/1-3131/english-ewt-ud-2.5-191206.udpipe -o $@.tmp
	echo '784bd0fa85e3d831fd02a55290d0acfd05c953159dc38cc33d52e1b28add9957  $@.tmp' | sha256sum -c
	mv $@.tmp $@

build/udpipe-1.3.1/src_lib_only/udpipe.cpp: build/ud.tgz
	tar xzf $< -C build udpipe-1.3.1/src_lib_only
	touch $@

build/udpipe.o: build/udpipe-1.3.1/src_lib_only/udpipe.cpp
	$(CXX) -std=c++11 -O2 -fPIC -w -c $< -o $@

build/dependency.so: src/dependency.cpp src/dependency.hpp build/udpipe.o Makefile
	$(CXX) $(CXXFLAGS) -shared -isystem build/udpipe-1.3.1/src_lib_only $< build/udpipe.o -lutf8proc -o $@

parser: build/dependency.so build/ewt.udpipe

build/vision: build/vision.o
	$(CXX) $< -lpng -lutf8proc -o $@

build:
	mkdir -p $@

build/duckdb: | build
	curl -fLsS $(URL)/duckdb_cli-linux-amd64.zip -o build/duckdb_cli.zip
	echo 'ea79eae4233f1aba9a020c8a61877de38a789bc62cdd37485d3589cd77dc0d3e  build/duckdb_cli.zip' | sha256sum -c
	unzip -oq build/duckdb_cli.zip duckdb -d build

build/libduckdb.so: | build
	curl -fLsS $(URL)/libduckdb-linux-amd64.zip -o build/libduckdb.zip
	echo '09cc288295964d897b47665d1898e16e8ef176cae9ea615797fc136eae15bd5d  build/libduckdb.zip' | sha256sum -c
	unzip -oq build/libduckdb.zip libduckdb.so -d build

$(HEADERS)/duckdb.hpp: | build
	curl -fLsS https://codeload.github.com/duckdb/duckdb/tar.gz/refs/tags/$(VERSION) -o build/src.tgz
	echo '43645e15419c6539bae6915ba397de6569e4a7ca0d502be95d653a78fdb0bece  build/src.tgz' | sha256sum -c
	tar xzf build/src.tgz -C build duckdb-1.4.4/src/include

build/%.o: src/%.cpp Makefile | build
	$(CXX) $(CXXFLAGS) -MMD -MP -isystem $(HEADERS) -c $< -o $@

-include $(wildcard build/*.d)

build/yoneda: build/build.o build/writer.o build/learn.o
	$(CXX) $^ $(LIBS) -o $@

build/storage.o: $(HEADERS)/duckdb.hpp

build/yoneda.duckdb_extension: build/storage.o build/writer.o build/learn.o build/query.o build/libduckdb.so Makefile
	$(CXX) -shared $(filter %.o,$^) -Lbuild -lduckdb -Wl,-rpath,'$$ORIGIN',-z,defs $(LIBS) -o $@
	# DuckDB append_metadata.cmake format: eight reversed slots and an unsigned footer.
	perl -e 'print "\0\x93\x04\x10duckdb_signature\x80\x04", pack("(a32)8", "", "", "", "CPP", "v0.1.0", "$(VERSION)", "linux_amd64", "4"), "\0" x 256' >> $@

test: all parser
	bash tests/integration.sh
	bash tests/segments.sh
	bash tests/learn.sh
	bash tests/vision.sh
	bash tests/video.sh
	bash tests/language.sh
	build/transactions $$(mktemp -d)
	node tests/watch.mjs
	node benchmarks/text/beir.mjs test

benchmark: all
	node benchmarks/text/beir.mjs yoneda
	node benchmarks/text/beir.mjs fts
	bash benchmarks/vision/run.sh
	bash benchmarks/vision/photos.sh
	bash benchmarks/video/run.sh

verify: all
	bash verification/run.sh

demo: all
	test -d build/support.yoneda || build/yoneda build build/support.yoneda tickets.txt examples.txt
	build/duckdb -unsigned -bail -c "LOAD './build/yoneda.duckdb_extension'; ATTACH 'build/support.yoneda' AS demo (TYPE yoneda, READ_ONLY); FROM yoneda_search('demo', 'mobile reimbursement');"
