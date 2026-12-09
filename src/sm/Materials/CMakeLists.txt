set (sm_material
    structuralmaterial.C
    linearelasticmaterial.C
    isolinearelasticmaterial.C
    ConcreteMaterials/idm1.C
    isodamagemodel.C
    structuralfe2material.C
    graddamagematerialextensioninterface.C
    MixedPressure/mixedpressurematerialextensioninterface.C
    )

set (sm_status
    structuralms.C
    InterfaceMaterials/structuralinterfacematerialstatus.C
    )

set (sm_interface_materials
    InterfaceMaterials/structuralinterfacematerial.C
    )

set (sm_materials
    ${sm_material}
    ${sm_interface_materials}
    ${sm_status}
    )

add_library(sm_materials
    ${LIB_TYPE}
    ${sm_materials}
    )
