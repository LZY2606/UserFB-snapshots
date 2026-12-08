// Stiff kinetics replay: integrates the problems our plant model team
// uses for nightly regression and prints accuracy / cost figures.
//
//   robertson : Robertson autocatalysis, t in [0, 4e7], observed at
//               log-spaced times through integrate_times + dense output
//   sampled   : same model on a fixed 500 s sampling clock
//   forced    : Prothero-Robinson type forced stiff equation
//               y' = -lambda (y - g(t)) + g'(t),  g(t) = sin(t) + cos(3t)
//               exact solution y = g(t); integrated with the controlled
//               stepper and compared against g at the observation times
//
// Usage: stiff_kinetics [robertson|sampled|forced|all]

#include <boost/numeric/odeint.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

using namespace boost::numeric::odeint;
typedef boost::numeric::ublas::vector< double > vector_type;
typedef boost::numeric::ublas::matrix< double > matrix_type;

static long g_rhs = 0 , g_jac = 0;

struct robertson
{
    void operator()( const vector_type &y , vector_type &dydt , double ) const
    {
        ++g_rhs;
        dydt[0] = -0.04 * y[0] + 1.0e4 * y[1] * y[2];
        dydt[2] = 3.0e7 * y[1] * y[1];
        dydt[1] = -dydt[0] - dydt[2];
    }
};

struct robertson_jac
{
    void operator()( const vector_type &y , matrix_type &J , double , vector_type &dfdt ) const
    {
        ++g_jac;
        J( 0 , 0 ) = -0.04;  J( 0 , 1 ) = 1.0e4 * y[2];            J( 0 , 2 ) = 1.0e4 * y[1];
        J( 2 , 0 ) = 0.0;    J( 2 , 1 ) = 6.0e7 * y[1];            J( 2 , 2 ) = 0.0;
        J( 1 , 0 ) = 0.04;   J( 1 , 1 ) = -J( 0 , 1 ) - J( 2 , 1 ); J( 1 , 2 ) = -1.0e4 * y[1];
        dfdt[0] = dfdt[1] = dfdt[2] = 0.0;
    }
};

static const double LAMBDA = 1.0e4;
static double g( double t ) { return std::sin( t ) + std::cos( 3.0 * t ); }
static double dg( double t ) { return std::cos( t ) - 3.0 * std::sin( 3.0 * t ); }
static double ddg( double t ) { return -std::sin( t ) - 9.0 * std::cos( 3.0 * t ); }

struct forced
{
    void operator()( const vector_type &y , vector_type &dydt , double t ) const
    {
        ++g_rhs;
        dydt[0] = -LAMBDA * ( y[0] - g( t ) ) + dg( t );
    }
};

struct forced_jac
{
    void operator()( const vector_type & , matrix_type &J , double t , vector_type &dfdt ) const
    {
        ++g_jac;
        J( 0 , 0 ) = -LAMBDA;
        dfdt[0] = LAMBDA * dg( t ) + ddg( t );
    }
};

static double now()
{
    return std::chrono::duration< double >( std::chrono::steady_clock::now().time_since_epoch() ).count();
}

static void run_robertson()
{
    const double tol = 1.0e-8;
    vector_type y( 3 );
    y[0] = 1.0; y[1] = 0.0; y[2] = 0.0;

    std::vector< double > times;
    times.push_back( 0.0 );
    for( int k = -5 ; k <= 7 ; ++k )
    {
        times.push_back( 1.0 * std::pow( 10.0 , k ) );
        times.push_back( 4.0 * std::pow( 10.0 , k ) );
    }
    times.shrink_to_fit();

    std::vector< std::pair< double , vector_type > > obs;
    g_rhs = g_jac = 0;
    double t0 = now();
    size_t steps = integrate_times( make_dense_output( tol , tol , rosenbrock4< double >() ) ,
            std::make_pair( robertson() , robertson_jac() ) , y ,
            times.begin() , times.end() , 1.0e-6 ,
            [&obs]( const vector_type &x , double t ) { obs.push_back( std::make_pair( t , x ) ); } );
    double el = now() - t0;

    std::printf( "robertson: t_end=%g steps=%zu rhs=%ld jac=%ld wall=%.3fs\n" ,
                 times.back() , steps , g_rhs , g_jac , el );
    for( size_t i = 0 ; i < obs.size() ; i += 4 )
        std::printf( "  t=%-8g y1=%.10e y2=%.10e y3=%.10e sum-1=%.2e\n" , obs[i].first ,
                     obs[i].second[0] , obs[i].second[1] , obs[i].second[2] ,
                     obs[i].second[0] + obs[i].second[1] + obs[i].second[2] - 1.0 );
    const vector_type &yl = obs.back().second;
    std::printf( "  t=%-8g y1=%.10e y2=%.10e y3=%.10e\n" , obs.back().first , yl[0] , yl[1] , yl[2] );
}

// Same chemistry, but written out on the plant historian's fixed
// sampling clock (every 500 s up to 2e6 s) for the trend screens.
static void run_sampled()
{
    const double tol = 1.0e-8;
    vector_type y( 3 );
    y[0] = 1.0; y[1] = 0.0; y[2] = 0.0;
    std::vector< double > times;
    for( int k = 0 ; k <= 4000 ; ++k )
        times.push_back( 500.0 * k );
    times.shrink_to_fit();
    double last[3] = { 0 , 0 , 0 };
    g_rhs = g_jac = 0;
    double t0 = now();
    size_t steps = integrate_times( make_dense_output( tol , tol , rosenbrock4< double >() ) ,
            std::make_pair( robertson() , robertson_jac() ) , y ,
            times.begin() , times.end() , 1.0e-6 ,
            [&last]( const vector_type &x , double ) { last[0] = x[0]; last[1] = x[1]; last[2] = x[2]; } );
    double el = now() - t0;
    std::printf( "sampled: %zu samples to t=%g steps=%zu rhs=%ld jac=%ld wall=%.3fs\n" ,
                 times.size() , times.back() , steps , g_rhs , g_jac , el );
    std::printf( "  t=%-8g y1=%.10e y2=%.10e y3=%.10e\n" , times.back() , last[0] , last[1] , last[2] );
}

static void run_forced()
{
    const double tols[] = { 1.0e-4 , 1.0e-6 , 1.0e-8 };
    for( double tol : tols )
    {
        vector_type y( 1 );
        y[0] = g( 0.0 );
        double maxerr = 0.0;
        g_rhs = g_jac = 0;
        size_t steps = integrate_adaptive( make_controlled( tol , tol , rosenbrock4< double >() ) ,
                std::make_pair( forced() , forced_jac() ) , y , 0.0 , 20.0 , 1.0e-3 ,
                [&maxerr]( const vector_type &x , double t ) {
                    double e = std::fabs( x[0] - g( t ) );
                    if( e > maxerr ) maxerr = e;
                } );
        std::printf( "forced: tol=%.0e steps=%zu rhs=%ld max|y-g|=%.3e (%.1f x tol)\n" ,
                     tol , steps , g_rhs , maxerr , maxerr / tol );
    }
}

int main( int argc , char **argv )
{
    const char *what = argc > 1 ? argv[1] : "all";
    if( !std::strcmp( what , "robertson" ) || !std::strcmp( what , "all" ) )
        run_robertson();
    if( !std::strcmp( what , "sampled" ) || !std::strcmp( what , "all" ) )
        run_sampled();
    if( !std::strcmp( what , "forced" ) || !std::strcmp( what , "all" ) )
        run_forced();
    return 0;
}
