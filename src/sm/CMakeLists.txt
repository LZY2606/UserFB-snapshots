set (sm_boundary_conditions
    transversereinfconstraint.C
    prescribeddispsliphomogenization.C
    prescribeddispslipbcdirichletrc.C
    prescribeddispslipbcneumannrc.C
    prescribeddispslipmultiple.C
    )

set (sm_crosssection
    CrossSections/structuralcrosssection.C
    CrossSections/simplecrosssection.C
    CrossSections/layeredcrosssection.C
    CrossSections/structuralinterfacecrosssection.C
    )

set (sm_emodel
    EngineeringModels/structengngmodel.C
    EngineeringModels/staticstructural.C
    EngineeringModels/nlinearstatic.C
    EngineeringModels/linearstatic.C
    EngineeringModels/adaptlinearstatic.C
    EngineeringModels/adaptnlinearstatic.C
    EngineeringModels/qclinearstatic.C
    )

set (sm_loads
    Loads/structtemperatureload.C
    Loads/constantpressureload.C
    Loads/structeigenstrainload.C
    )

set (sm_error
    ErrorEstimators/huertaerrorestimator.C
    ErrorEstimators/zzerrorestimator.C
    )

set (sm_export
    export/gnuplotexportmodule.C
    )

set (sm_barrier
    )

set (sm_xfem
    xfem/xfemstructuralelementinterface.C
    xfem/enrichmentitems/crack.C
    xfem/enrichmentitems/delamination.C
    xfem/enrichmentitems/shellcrack.C
    xfem/propagationlaws/plhoopstresscirc.C
    xfem/propagationlaws/plprincipalstrain.C
    xfem/propagationlaws/plmaterialforce.C
    xfem/propagationlaws/plczdamageradius.C
    xfem/xfemstructuremanager.C
    xfem/matforceevaluator.C
    xfem/nucleationcriteria/ncprincipalstress.C
    xfem/nucleationcriteria/ncprincipalstrain.C
    EngineeringModels/xfemsolverinterface.C
    )


set (sm_contact
  Contact/ContactElement/structuralcontactelement.C
  Contact/structuralpenaltycontactbc.C
  Contact/ContactSurface/structuralfecontactsurface.C
  )

set (sm_unsorted
    refinedelement.C
    refinedmesh.C
    stressstrainbasevector.C stressvector.C strainvector.C
    mappers/primvarmapper.C
    )

set (sm_parallel
    FETISolver/feticommunicator.C
    FETISolver/fetiboundarydofman.C
    FETISolver/fetisolver.C
    )

set (sm_quasicontinuum
    Quasicontinuum/quasicontinuum.C
    Quasicontinuum/quasicontinuumnumberingscheme.C
    Quasicontinuum/fullsolveddomain.C
    Quasicontinuum/geometrygenerator.C
    )

set (sm
    ${sm_crosssection}
    ${sm_loads}
    ${sm_emodel}
    ${sm_export}
    ${sm_barrier}
    ${sm_error}
    ${sm_xfem}
    ${sm_unsorted}
    ${sm_new}
    ${sm_boundary_conditions}
    ${sm_quasicontinuum}
    ${sm_contact} 
    )

if (USE_MPI_PARALLEL)
    list (APPEND sm ${sm_parallel})
endif ()

add_library(sm
    ${LIB_TYPE}
    ${sm}
    )

# Not included:
#pnldeidynamiccomm
