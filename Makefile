VERSION := v1.4.4
URL := https://github.com/duckdb/duckdb/releases/download/$(VERSION)
HEADERS := build/duckdb-1.4.4/src/include
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -fPIC
LIBS := -lroaring -lutf8proc

.PHONY: all test demo
all: build/yoneda build/yoneda.duckdb_extension build/duckdb build/transactions

build/transactions: tests/transactions.cpp build/libduckdb.so $(HEADERS)/duckdb.hpp Makefile
	$(CXX) -std=c++17 -O1 -Wall -Wextra -isystem $(HEADERS) $< -Lbuild -lduckdb -Wl,-rpath,'$$ORIGIN' -o $@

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

test: all
	bash tests/integration.sh
	bash tests/segments.sh
	bash tests/learn.sh
	build/transactions $$(mktemp -d)
	node tests/watch.mjs

demo: all
	test -d build/support.yoneda || build/yoneda build build/support.yoneda tickets.txt examples.txt
	build/duckdb -unsigned -bail -c "LOAD './build/yoneda.duckdb_extension'; ATTACH 'build/support.yoneda' AS demo (TYPE yoneda, READ_ONLY); FROM yoneda_search('demo', 'mobile reimbursement');"
