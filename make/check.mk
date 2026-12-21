#      This file is part of the KoraOS project.
#  Copyright (C) 2015  <Fabien Bavent>
#
#  This program is free software: you can redistribute it and/or modify
#  it under the terms of the GNU Affero General Public License as
#  published by the Free Software Foundation, either version 3 of the
#  License, or (at your option) any later version.
#
#  This program is distributed in the hope that it will be useful,
#  but WITHOUT ANY WARRANTY; without even the implied warranty of
#  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#  GNU Affero General Public License for more details.
#
#  You should have received a copy of the GNU Affero General Public License
#  along with this program.  If not, see <http://www.gnu.org/licenses/>.
# -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-

SED_LCOV  = -e '/SF:\/usr.*/,/end_of_record/d'
SED_LCOV += -e '/SF:.*\/tests\/.*/,/end_of_record/d'

# Run tests under valgrind when available (Linux), plainly otherwise (macOS)
ifeq ($(shell command -v valgrind 2> /dev/null),)
CHECK_MODE ?= run
else
CHECK_MODE ?= val
endif

check: $(patsubst %,$(CHECK_MODE)_%,$(CHECKS))

split_coverage: $(patsubst %,cov_%,$(CHECKS))

# Portable in-place filter (BSD sed has no `-i` without suffix)
define lcov_filter
$(S) sed $(SED_LCOV) $(1) > $(1).tmp && mv $(1).tmp $(1)
endef

coverage.lcov: check
	$(V) lcov --rc lcov_branch_coverage=1 -c --directory . -b . -o coverage.lcov
	$(call lcov_filter,coverage.lcov)

do_coverage:
	$(V) lcov --rc lcov_branch_coverage=1 -c --directory . -b . -o coverage.lcov
	$(call lcov_filter,coverage.lcov)
	$(V) genhtml --rc lcov_branch_coverage=1 -o coverage coverage.lcov

coverage: coverage.lcov
	$(V) genhtml --rc lcov_branch_coverage=1 -o coverage coverage.lcov

%.lcov: $(bindir)/%
	$(S) find . -name '*.gcda' -exec rm -f {} +
	$(V) $<
	$(V) lcov --rc lcov_branch_coverage=1 -c --directory . -b . -o $@ >/dev/null
	$(call lcov_filter,$@)

cov_%: %.lcov
	$(V) genhtml --rc lcov_branch_coverage=1 -o $@ $< >/dev/null

run_%: $(bindir)/%
	$(V) $< > $@ 2>&1 || { cat $@; exit 1; }
	$(S) cat $@

val_%: $(bindir)/%
	$(V) valgrind --error-exitcode=9 --leak-check=full --show-leak-kinds=all $< > $@ 2>&1 || { cat $@; exit 1; }
	$(S) cat $@

.PHONY: check coverage do_coverage split_coverage
