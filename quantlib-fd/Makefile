# Minimal build of the QuantLib finite-difference framework (subset of QuantLib 1.4x).
# Requires Boost headers (set BOOST_INC if not in a default include path).

CXX ?= c++
BOOST_INC ?= $(shell [ -d /opt/homebrew/include/boost ] && echo /opt/homebrew/include || ([ -d /usr/local/include/boost ] && echo /usr/local/include))
CXXFLAGS ?= -std=c++17 -O2 -w
CPPFLAGS += -I. $(if $(BOOST_INC),-I$(BOOST_INC))

SRCS = \
    ql/errors.cpp \
    ql/exercise.cpp \
    ql/instruments/payoffs.cpp \
    ql/interestrate.cpp \
    ql/math/distributions/normaldistribution.cpp \
    ql/math/errorfunction.cpp \
    ql/math/integrals/integral.cpp \
    ql/math/matrix.cpp \
    ql/math/matrixutilities/bicgstab.cpp \
    ql/math/matrixutilities/gmres.cpp \
    ql/methods/finitedifferences/meshers/concentrating1dmesher.cpp \
    ql/methods/finitedifferences/meshers/fdmblackscholesmesher.cpp \
    ql/methods/finitedifferences/meshers/fdmmeshercomposite.cpp \
    ql/methods/finitedifferences/operators/fdmblackscholesop.cpp \
    ql/methods/finitedifferences/operators/fdmlinearoplayout.cpp \
    ql/methods/finitedifferences/operators/firstderivativeop.cpp \
    ql/methods/finitedifferences/operators/secondderivativeop.cpp \
    ql/methods/finitedifferences/operators/triplebandlinearop.cpp \
    ql/methods/finitedifferences/schemes/craigsneydscheme.cpp \
    ql/methods/finitedifferences/schemes/cranknicolsonscheme.cpp \
    ql/methods/finitedifferences/schemes/douglasscheme.cpp \
    ql/methods/finitedifferences/schemes/expliciteulerscheme.cpp \
    ql/methods/finitedifferences/schemes/hundsdorferscheme.cpp \
    ql/methods/finitedifferences/schemes/impliciteulerscheme.cpp \
    ql/methods/finitedifferences/schemes/methodoflinesscheme.cpp \
    ql/methods/finitedifferences/schemes/modifiedcraigsneydscheme.cpp \
    ql/methods/finitedifferences/solvers/fdm1dimsolver.cpp \
    ql/methods/finitedifferences/solvers/fdmbackwardsolver.cpp \
    ql/methods/finitedifferences/solvers/fdmblackscholessolver.cpp \
    ql/methods/finitedifferences/solvers/fdmamericanrannechengine.cpp \
    ql/methods/finitedifferences/stepconditions/fdmamericanstepcondition.cpp \
    ql/methods/finitedifferences/stepconditions/fdmbermudanstepcondition.cpp \
    ql/methods/finitedifferences/stepconditions/fdmsnapshotcondition.cpp \
    ql/methods/finitedifferences/stepconditions/fdmstepconditioncomposite.cpp \
    ql/methods/finitedifferences/tridiagonaloperator.cpp \
    ql/methods/finitedifferences/utilities/fdmdividendhandler.cpp \
    ql/methods/finitedifferences/utilities/fdminnervaluecalculator.cpp \
    ql/methods/finitedifferences/utilities/fdmquantohelper.cpp \
    ql/patterns/observable.cpp \
    ql/pricingengines/blackformula.cpp \
    ql/processes/blackscholesprocess.cpp \
    ql/processes/eulerdiscretization.cpp \
    ql/settings.cpp \
    ql/stochasticprocess.cpp \
    ql/termstructure.cpp \
    ql/termstructures/volatility/equityfx/blackvariancecurve.cpp \
    ql/termstructures/volatility/equityfx/blackvoltermstructure.cpp \
    ql/termstructures/volatility/equityfx/blackvoltimeextrapolation.cpp \
    ql/termstructures/volatility/equityfx/localvolsurface.cpp \
    ql/termstructures/volatility/equityfx/localvoltermstructure.cpp \
    ql/termstructures/volatility/smilesection.cpp \
    ql/termstructures/voltermstructure.cpp \
    ql/termstructures/yield/flatforward.cpp \
    ql/termstructures/yield/zeroyieldstructure.cpp \
    ql/termstructures/yieldtermstructure.cpp \
    ql/time/calendar.cpp \
    ql/time/date.cpp \
    ql/time/daycounters/actual365fixed.cpp \
    ql/time/frequency.cpp \
    ql/utilities/dataformatters.cpp

OBJS = $(SRCS:%.cpp=build/%.o)

all: libqlfd.a

libqlfd.a: $(OBJS)
	rm -f $@
	ar rcs $@ $(OBJS)

build/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

examples/american_ladder: examples/american_ladder.cpp libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) $< libqlfd.a -o $@

demo: examples/american_ladder
	./examples/american_ladder

clean:
	rm -rf build libqlfd.a examples/american_ladder

.PHONY: all demo clean

-include $(OBJS:.o=.d)
