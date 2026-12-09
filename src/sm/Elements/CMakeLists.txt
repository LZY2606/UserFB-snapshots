set (sm_element
    structuralelementevaluator.C
    structuralelement.C
    nlstructuralelement.C
    structural2delement.C
    structural3delement.C
    Bars/truss1d.C
    PlaneStrain/quad1planestrain.C
    PlaneStrain/trplanestrain.C
    PlaneStress/planestresselementevaluator.C
    PlaneStress/trplanstrss.C
    PlaneStress/planstrss.C
    3D/lspace.C
    3D/ltrspace.C
    3D/ltrspaceboundary.C
    Beams/libeam3d.C
    Beams/libeam3dboundary.C
    Beams/beambaseelement.C
    Beams/beam2d.C
    Beams/beam3d.C
    Shells/shell7base.C
    Shells/shell7basexfem.C
    )

set (sm_interface_elements
    Interfaces/structuralinterfaceelement.C
    )

set (sm_elements
    ${sm_element}
    ${sm_interface_elements}
)

add_library(sm_elements
    ${LIB_TYPE}
    ${sm_elements}
    )
