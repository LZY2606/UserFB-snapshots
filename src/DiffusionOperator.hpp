/*------------------------------------------------------------------------------

   MiniLight C++ : minimal global illumination renderer
   Non-local surface diffusion operator : sparse operator and response rows

   http://www.hxa.name/minilight

------------------------------------------------------------------------------*/


#ifndef DiffusionOperator_h
#define DiffusionOperator_h


#include <cstddef>
#include <list>
#include <map>
#include <vector>

#include "Vector3f.hpp"




#include "hxa7241_minilight.hpp"
namespace hxa7241_minilight
{

   class Scene;


/**
 * Sparse surface operator for one diffusion group.<br/><br/>
 *
 * Stores only the graph Laplacian of shared edges plus the diagonal areas.
 * Response rows are obtained by a preconditioned conjugate-gradient solve, and
 * only at most rowCapacity of them are kept. A full dense inverse is never
 * formed.<br/><br/>
 *
 * Entries (local indices) are ordered by ascending original Scene face number.
 *
 * @invariants
 * * faces_m is strictly increasing
 * * areas_m[i] == world area of faces_m[i], finite and > 0
 * * adj_m[i] holds each shared-edge neighbour once, weight finite and >= 0
 * * diag_m[i] == areas_m[i] + length2_m * sum of incident weights
 */
class DiffusionOperator
{
/// standard object services ---------------------------------------------------
public:
            DiffusionOperator();

            DiffusionOperator( const Scene&                   scene,
                               const std::vector<std::size_t>& faces,
                               real64                         length,
                               std::size_t                    rowCapacity );

           ~DiffusionOperator();

   DiffusionOperator( DiffusionOperator&& ) noexcept;
   DiffusionOperator& operator=( DiffusionOperator&& ) noexcept;

private:
            DiffusionOperator( const DiffusionOperator& );
   DiffusionOperator& operator=( const DiffusionOperator& );
public:


/// queries --------------------------------------------------------------------
           std::size_t getFaceCount()                                     const;
           std::size_t getAdjacencyCount()                                const;
           std::size_t getCoefficientCount()                              const;
           std::size_t getRowCapacity()                                   const;
           std::size_t getCachedRowCount()                                const;
           std::size_t getSolveCount()                                    const;

           std::size_t getOriginalFace( std::size_t local )               const;
           real64      getArea( std::size_t local )                       const;
           const Vector3f& getCenter( std::size_t local )                 const;

           // response row probabilities in local (== ascending original) order
           const std::vector<double>& getResponseRow(
                               std::size_t local,
                               real64&     residual_o )                  const;


/// implementation -------------------------------------------------------------
protected:
           void buildTopology( const Scene&                    scene,
                               const std::vector<std::size_t>& faces );

           void solveRow( std::size_t local,
                          std::vector<double>& row_o,
                          real64&     residual_o )                   const;

           void multiply( const std::vector<double>& x,
                          std::vector<double>&       y )                const;

           bool applyPreconditioner( const std::vector<double>& r,
                                     std::vector<double>&       z )      const;

           void buildPreconditioner();


/// types ----------------------------------------------------------------------
protected:
   struct Edge
   {
      std::size_t other;
      real64      weight;
   };

   struct CachedRow
   {
      std::vector<double> probability;
      real64              residual;
   };


/// fields ---------------------------------------------------------------------
private:
   std::vector<std::size_t> faces_m;
   std::vector<real64>      areas_m;
   std::vector<Vector3f>    centers_m;

   // full symmetric adjacency (both directions), sorted by neighbour index
   std::vector<std::vector<Edge> > adj_m;

   std::vector<real64> diag_m;

   // connected components: coupling between distinct components is exactly 0
   std::vector<std::size_t>              componentOf_m;
   std::vector<std::vector<std::size_t> > components_m;

   real64      length2_m;
   std::size_t adjacencyCount_m;
   std::size_t coefficientCount_m;
   std::size_t rowCapacity_m;

   // incomplete-Cholesky (level zero) factor, aligned with the adjacency slots:
   // slot for neighbour j<i holds L_ij, slot for neighbour j>i holds L_ji
   std::vector<std::vector<real64> > factor_m;
   std::vector<real64> diagFactor_m;
   bool preconditionerOk_m;

   mutable std::map<std::size_t,CachedRow> cache_m;
   mutable std::list<std::size_t>          cacheOrder_m;
   mutable std::size_t                     solveCount_m;
};


}//namespace




#endif//DiffusionOperator_h
