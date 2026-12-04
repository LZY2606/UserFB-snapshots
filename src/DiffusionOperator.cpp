/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer

   Surface-diffusion operator for one connected face group.

------------------------------------------------------------------------------*/


#include <cmath>
#include <limits>
#include <stdexcept>

#include "DiffusionOperator.hpp"


using namespace hxa7241_minilight;




/// standard object services ---------------------------------------------------

DiffusionOperator::DiffusionOperator
(
   const std::size_t                    faceCount,
   std::vector<double>                  areas,
   std::vector<std::vector<Adjacency> > adjacencies,
   const double                         length,
   const std::size_t                    rowCapacity
)
 : faceCount_m   ( faceCount )
 , areas_m       ( std::move( areas ) )
 , adjacencies_m ( std::move( adjacencies ) )
 , diagonal_m    ( faceCount, 0.0 )
 , length2_m     ( length * length )
 , rowCapacity_m ( rowCapacity )
 , cache_m       ( rowCapacity )
 , stamp_m       ( 0 )
 , solves_m      ( 0 )
{
   for( std::size_t i = 0;  i < faceCount_m;  ++i )
   {
      for( std::size_t k = 0;  k < adjacencies_m[i].size();  ++k )
      {
         diagonal_m[i] += adjacencies_m[i][k].weight;
      }
   }

   for( std::size_t i = 0;  i < cache_m.size();  ++i )
   {
      cache_m[i].valid = false;
      cache_m[i].index = 0;
      cache_m[i].residual = 0.0;
      cache_m[i].stamp = 0;
   }
}




/// queries --------------------------------------------------------------------

DiffusionOperator::Row DiffusionOperator::row
(
   const std::size_t index
) const
{
   if( index >= faceCount_m )
      throw std::invalid_argument( "DiffusionOperator row index out of range" );

   // cached response row?
   for( std::size_t i = 0;  i < cache_m.size();  ++i )
   {
      if( cache_m[i].valid && (cache_m[i].index == index) )
      {
         cache_m[i].stamp = ++stamp_m;
         Row result;
         result.probability = cache_m[i].probability;
         result.residual    = cache_m[i].residual;
         return result;
      }
   }

   // solve for this row, then insert it into the bounded cache
   Row result( solve( index ) );

   std::size_t slot = 0;
   for( std::size_t i = 0;  i < cache_m.size();  ++i )
   {
      if( !cache_m[i].valid )
      {
         slot = i;
         break;
      }
      slot = (cache_m[i].stamp < cache_m[slot].stamp) ? i : slot;
   }

   cache_m[slot].valid       = true;
   cache_m[slot].index       = index;
   cache_m[slot].probability = result.probability;
   cache_m[slot].residual    = result.residual;
   cache_m[slot].stamp       = ++stamp_m;

   return result;
}


std::size_t DiffusionOperator::getFaceCount() const
{
   return faceCount_m;
}


std::size_t DiffusionOperator::getAdjacencies() const
{
   std::size_t total = 0;
   for( std::size_t i = 0;  i < adjacencies_m.size();  ++i )
   {
      total += adjacencies_m[i].size();
   }
   return total / 2;
}


std::size_t DiffusionOperator::getCoefficients() const
{
   // non-zero coefficients of the stored system matrix B:
   // one diagonal entry per face, plus both directions of every internal edge
   return faceCount_m + (2 * getAdjacencies());
}


std::size_t DiffusionOperator::getCachedRows() const
{
   std::size_t total = 0;
   for( std::size_t i = 0;  i < cache_m.size();  ++i )
   {
      total += cache_m[i].valid ? 1u : 0u;
   }
   return total;
}


std::uint64_t DiffusionOperator::getSolves() const
{
   return solves_m;
}


double DiffusionOperator::getArea
(
   const std::size_t index
) const
{
   if( index >= faceCount_m )
      throw std::invalid_argument( "DiffusionOperator area index out of range" );

   return areas_m[index];
}




/// implementation -------------------------------------------------------------

void DiffusionOperator::multiply
(
   const std::vector<double>& in,
   std::vector<double>&       out
) const
{
   for( std::size_t i = 0;  i < faceCount_m;  ++i )
   {
      double value = areas_m[i] * in[i];
      if( length2_m > 0.0 )
      {
         double laplacian = diagonal_m[i] * in[i];
         for( std::size_t k = 0;  k < adjacencies_m[i].size();  ++k )
         {
            laplacian -= adjacencies_m[i][k].weight *
               in[ adjacencies_m[i][k].face ];
         }
         value += length2_m * laplacian;
      }
      out[i] = value;
   }
}


DiffusionOperator::Row DiffusionOperator::solve
(
   const std::size_t index
) const
{
   Row result;
   result.probability.assign( faceCount_m, 0.0 );
   result.residual = 0.0;
   ++solves_m;

   // zero scale: B = M, so F = I
   if( !(length2_m > 0.0) )
   {
      result.probability[index] = 1.0;
      return result;
   }

   const std::size_t n = faceCount_m;

   std::vector<double> x( n, 0.0 );
   std::vector<double> r( n, 0.0 );
   std::vector<double> p( n, 0.0 );
   std::vector<double> q( n, 0.0 );
   std::vector<double> z( n, 0.0 );

   // r = e_i - B*x, with x = 0
   r[index] = 1.0;

   // Jacobi preconditioner
   for( std::size_t i = 0;  i < n;  ++i )
      z[i] = r[i] / (areas_m[i] + (length2_m * diagonal_m[i]));
   p = z;

   double rz = 0.0;
   for( std::size_t i = 0;  i < n;  ++i )
      rz += r[i] * z[i];

   const std::size_t maxIterations = (3 * n) + 64;
   const double      tolerance     = 1e-13;

   std::size_t iteration = 0;
   for( ;  iteration < maxIterations;  ++iteration )
   {
      multiply( p, q );

      double pq = 0.0;
      for( std::size_t i = 0;  i < n;  ++i )
         pq += p[i] * q[i];

      if( !(pq > 0.0) )
         break;

      const double alpha = rz / pq;
      for( std::size_t i = 0;  i < n;  ++i )
      {
         x[i] += alpha * p[i];
         r[i] -= alpha * q[i];
      }

      double maxAbs = 0.0;
      for( std::size_t i = 0;  i < n;  ++i )
      {
         const double abs = std::fabs( r[i] );
         if( maxAbs < abs ) maxAbs = abs;
      }
      if( maxAbs <= tolerance )
         break;

      for( std::size_t i = 0;  i < n;  ++i )
         z[i] = r[i] / (areas_m[i] + (length2_m * diagonal_m[i]));

      double rzNext = 0.0;
      for( std::size_t i = 0;  i < n;  ++i )
         rzNext += r[i] * z[i];

      if( !(rzNext > 0.0) )
         break;

      const double beta = rzNext / rz;
      for( std::size_t i = 0;  i < n;  ++i )
         p[i] = z[i] + (beta * p[i]);

      rz = rzNext;
   }

   // measure the relative infinity norm residual from the actual solution
   {
      multiply( x, q );
      double maxAbs = 0.0;
      for( std::size_t i = 0;  i < n;  ++i )
      {
         const double target = (i == index) ? 1.0 : 0.0;
         const double abs = std::fabs( q[i] - target );
         if( maxAbs < abs ) maxAbs = abs;
      }
      result.residual = maxAbs;
   }

   // F(i,j) = A_j * (B^-1)_ij
   for( std::size_t i = 0;  i < n;  ++i )
      result.probability[i] = areas_m[i] * x[i];

   return result;
}
