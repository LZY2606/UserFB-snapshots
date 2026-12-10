# gohistogram - Histograms in Go

![build status](https://circleci.com/gh/VividCortex/gohistogram.png?circle-token=d37ec652ea117165cd1b342400a801438f575209)

This package provides [Streaming Approximate Histograms](https://vividcortex.com/blog/2013/07/08/streaming-approximate-histograms/)
for efficient quantile approximations.

The histograms in this package use a deterministic rank-error-bounded
quantile summary in the style of Greenwald & Khanna's *Space-efficient
online computation of quantile summaries*. Samples are buffered and merged
into an ordered list of weighted entries whose rank uncertainty is bounded
by a small constant. Answers therefore do not depend on the order in which
samples arrive, duplicate values are preserved exactly, and results scale
exactly when the input is multiplied by a power of two.

Another implementation can be found in the Apache Hive project (see
[NumericHistogram](http://hive.apache.org/docs/r0.11.0/api/org/apache/hadoop/hive/ql/udf/generic/NumericHistogram.html)).

An example:

![histogram](http://i.imgur.com/5OplaRs.png)

The accurate method of calculating quantiles (like percentiles) requires
data to be sorted. Streaming histograms make it possible to approximate
quantiles without sorting (or even individually storing) values.

NumericHistogram is the more basic implementation of a streaming
histogram. WeightedHistogram applies exponential decay to sample weights,
giving recent samples more influence. Passing an alpha of 1 disables decay
and yields the same accuracy as NumericHistogram.

A maximum bin size is passed as the constructor's first argument. It is a
hint for how much memory to reserve; the accuracy of the answers is governed
by an internal rank-error bound rather than by the bin count.

A picture of kittens:

![stack of kittens](http://i.imgur.com/QxRTWAE.jpg)

## Getting started

### Using in your own code

    $ go get github.com/VividCortex/gohistogram
    
```go
import "github.com/VividCortex/gohistogram"
```

### Running tests and making modifications

Get the code into your workspace:

    $ cd $GOPATH
    $ git clone git@github.com:VividCortex/gohistogram.git ./src/github.com/VividCortex/gohistogram

You can run the tests now:

    $ cd src/github.com/VividCortex/gohistogram
    $ go test .

## API Documentation

Full source documentation can be found [here][godoc].

[godoc]: http://godoc.org/github.com/VividCortex/gohistogram

## Contributing

We only accept pull requests for minor fixes or improvements. This includes:

* Small bug fixes
* Typos
* Documentation or comments

Please open issues to discuss new features. Pull requests for new features will be rejected,
so we recommend forking the repository and making changes in your fork for your use case.

## License

Copyright (c) 2013 VividCortex

Released under MIT License. Check `LICENSE` file for details.
