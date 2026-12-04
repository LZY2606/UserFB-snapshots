/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer

   Surface-diffusion operator for one connected face group.

------------------------------------------------------------------------------*/


#ifndef DiffusionOperator_h
#define DiffusionOperator_h


#include <cstddef>
#include <cstdint>
#include <vector>


#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{


/**
 * Sparse area-mass / shared-edge operator for one diffusion group.<br/><br/>
 *
 * Stores the graph Laplacian L and the diagonal mass matrix M, and solves
 * (M + length^2 L) z = e_i for requested rows only.  The returned response
 * row is F(i,.) = A_j z_j, i.e. the area-weighted inverse.  Cached rows are
 * bounded by rowCapacity; no dense inverse is ever formed.<br/><br/>
 *
 * Constant apart from its bounded response-row cache.
 */
class DiffusionOperator
{
public:
   struct Adjacency
   {
      std::size_t face;
      double      weight;
   };

   struct Row
   {
      std::vector<double> probability;
      double              residual;
   };

   DiffusionOperator( std::size_t                          faceCount,
                      std::vector<double>                areas,
                      std::vector<std::vector<Adjacency> > adjacencies,
                      double                             length,
                      std::size_t                        rowCapacity );

   Row           row( std::size_t index )                          const;

   std::size_t   getFaceCount()                                    const;
   std::size_t   getAdjacencies()                                  const;
   std::size_t   getCoefficients()                                 const;
   std::size_t   getCachedRows()                                   const;
   std::uint64_t getSolves()                                       const;
   double        getArea( std::size_t index )                      const;

private:
   void multiply( const std::vector<double>& in,
                  std::vector<double>&       out )                const;

   Row  solve( std::size_t index )                                 const;

private:
   std::size_t                          faceCount_m;
   std::vector<double>                  areas_m;
   std::vector<std::vector<Adjacency> > adjacencies_m;
   std::vector<double>                  diagonal_m;    // diagonal of L
   double                               length2_m;
   std::size_t                          rowCapacity_m;

   struct Cached
   {
      bool                valid;
      std::size_t         index;
      std::vector<double> probability;
      double              residual;
      std::uint64_t       stamp;
   };

   mutable std::vector<Cached> cache_m;
   mutable std::uint64_t       stamp_m;
   mutable std::uint64_t       solves_m;
};


}//namespace




#endif//DiffusionOperator_h
