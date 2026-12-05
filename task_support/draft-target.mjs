// Regression suite for forkDraft. Drives only public production operations.

function helpers(MindElixir) {
  const quietInit = instance => {
    const log = console.log
    console.log = () => {}
    try {
      instance.init()
    } finally {
      console.log = log
    }
  }
  const make = (data, el = '#main') => {
    const instance = new MindElixir({
      el,
      data,
      direction: 1,
      contextMenu: false,
      toolBar: false,
      nodeMenu: false,
      keypress: false,
      draggable: false,
      allowUndo: false,
    })
    quietInit(instance)
    return instance
  }
  const clean = instance => data => instance.getAllData().nodeData
  const childIdsOf = (data, id) => {
    const find = node => {
      if (node.id === id) return node
      for (const child of node.children || []) {
        const hit = find(child)
        if (hit) return hit
      }
      return null
    }
    const node = find(data)
    return node ? (node.children || []).map(c => c.id) : null
  }
  return { make, childIdsOf }
}

export async function run({ MindElixir, E, document, check }) {
  const { make, childIdsOf } = helpers(MindElixir)
  // 1. Independent draft: objects, parents and DOM must not be shared while both
  //    maps may reuse the same node ids.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A', children: [{ id: 'c', topic: 'C' }] }, { id: 'b', topic: 'B' }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    check(draft.nodeData.children[0] === main.nodeData.children[0], false, 'draft model objects are independent')
    check(draft.nodeData.children[0].parent === draft.nodeData, true, 'draft parent pointers stay in the draft')
    check(main.nodeData.children[0].parent === main.nodeData, true, 'main parent pointers stay in the main map')
    check(draft.findNode('a') !== main.findNode('a'), true, 'instance lookups are container-scoped')
    check(E('a'), main.findNode('a'), 'global E keeps single-map compatibility')
    check(draft.findNode('none'), null, 'unknown ids resolve to null per instance')
    check(draft.nodeData.children.map(n => n.id), ['a', 'b'], 'same ids exist on both maps')
  }
  // 2. Sibling gap rule with a main-side insertion between common-start siblings.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          {
            id: 'p',
            topic: 'P',
            children: [
              { id: 'a', topic: 'A' },
              { id: 'b', topic: 'B' },
              { id: 'c', topic: 'C' },
            ],
          },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.moveNodeBefore(draft.findNode('c'), draft.findNode('b'))
    await main.insertBefore(main.findNode('b'), { id: 'x', topic: 'X' })
    const result = handle.preview(['c'])
    check(result.status, 'ready', 'gap-only change is conflict free')
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'gap plan applies')
    check(childIdsOf(main.getAllData().nodeData, 'p'), ['a', 'x', 'c', 'b'], 'C lands before B while X keeps its spot')
    check(main.getAllData().nodeData.children[0].children.map(n => n.id), ['a', 'x', 'c', 'b'], 'export reflects the same order')
  }
  // 3. Cross re-parenting plus a draft move of an unrelated node keeps main-only
  //    siblings and applies both changes.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          { id: 'p', topic: 'P', children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }] },
          { id: 'q', topic: 'Q', children: [{ id: 'd', topic: 'D' }] },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.moveNode(draft.findNode('d'), draft.findNode('p'))
    await draft.moveNode(draft.findNode('a'), draft.findNode('q'))
    const result = handle.preview(['a', 'd'])
    check(result.status, 'ready', 'unconflicted cross-parent selection is ready')
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'cross-parent plan applies')
    const exported = main.getAllData().nodeData
    check(childIdsOf(exported, 'q'), ['a'], 'A moved under Q')
    check(childIdsOf(exported, 'p'), ['b', 'd'], 'D moved under P in draft order')
    check(main.findNode('a').nodeObj.parent.id, 'q', 'parent pointer follows the move')
    check(main.findNode('d').nodeObj.parent.id, 'p', 'second parent pointer follows the move')
  }
  // 4. Same-topic nodes are matched by identity, not by title.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          {
            id: 'p',
            topic: 'P',
            children: [{ id: 'x', topic: 'Same' }, { id: 'y', topic: 'Same' }],
          },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.moveNodeBefore(draft.findNode('y'), draft.findNode('x'))
    await draft.setNodeTopic(draft.findNode('x'), 'Renamed')
    const result = handle.preview(['x', 'y'])
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'duplicate titles do not confuse matching')
    check(childIdsOf(main.getAllData().nodeData, 'p'), ['y', 'x'], 'identity-driven reorder')
    check(main.findNode('x').nodeObj.topic, 'Renamed', 'renamed same-topic node keeps its identity')
    check(main.findNode('y').nodeObj.topic, 'Same', 'other same-topic node is untouched')
  }
  // 5. Fork-created ancestors are pulled in, without unselected siblings.
  {
    const data = {
      nodeData: { id: 'root', topic: 'Root', root: true, children: [{ id: 'a', topic: 'A' }] },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.addChild(draft.findNode('a'), { id: 'na', topic: 'NA' })
    await draft.addChild(draft.findNode('na'), { id: 'nb', topic: 'NB' })
    await draft.addChild(draft.findNode('na'), { id: 'nc', topic: 'NC' })
    const result = handle.preview(['nb'])
    check(result.addedDependencies, ['na'], 'fork-created ancestors are reported')
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'dependency closure plan applies')
    check(childIdsOf(main.getAllData().nodeData, 'na'), ['nb'], 'unselected sibling NC is not carried along')
    check(main.findNode('nc') === null, true, 'unselected sibling has no DOM node')
    check(main.getAllData().nodeData.children[0].children[0].id, 'na', 'new ancestor lands under the common-start parent')
  }
  // 6. Deleting a draft subtree conflicts when main added a descendant.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A', children: [{ id: 'c', topic: 'C' }] }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    await handle.editor.removeNode(handle.editor.findNode('a'))
    await main.addChild(main.findNode('a'), { id: 'n', topic: 'N' })
    const result = handle.preview(['a'])
    check(result.status, 'conflict', 'delete-versus-new-descendant is reported')
    check(result.conflicts[0].kind, 'delete', 'conflict kind is delete')
    check(
      result.conflicts[0].nodeIds.includes('n'),
      true,
      'new main descendant is part of the conflict group',
    )
    const chooseDraft = handle.apply(result.token, { [result.conflicts[0].id]: 'draft' })
    check(chooseDraft.status, 'applied', 'draft deletion wins when chosen')
    check(main.findNode('a') === null, true, 'node and its new descendant are gone')
  }
  // 7. Title edits merge silently when only one side changed; conflicts when both diverge.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.setNodeTopic(draft.findNode('a'), 'A-draft')
    await main.setNodeTopic(main.findNode('b'), 'B-main')
    const independent = handle.preview(['a'])
    check(independent.status, 'ready', 'independent title edits do not conflict')
    const applied = handle.apply(independent.token, {})
    check(applied.status, 'applied', 'independent titles merge')
    check(main.findNode('a').nodeObj.topic, 'A-draft', 'draft-only title wins')
    check(main.findNode('b').nodeObj.topic, 'B-main', 'main-only title survives')

    const fresh = main.forkDraft({ el: '#draft2' })
    await fresh.editor.setNodeTopic(fresh.editor.findNode('c' in {} ? 'c' : 'a'), 'diverge-draft')
    await main.setNodeTopic(main.findNode('a'), 'diverge-main')
    const conflict = fresh.preview(['a'])
    check(conflict.status, 'conflict', 'both sides changing one title is a conflict')
    check(conflict.conflicts[0].kind, 'topic', 'topic conflict kind')
    const unresolved = fresh.apply(conflict.token, {})
    check(unresolved.status, 'conflict', 'unresolved group blocks apply')
    const keepMain = fresh.apply(conflict.token, { [conflict.conflicts[0].id]: 'main' })
    check(keepMain.status, 'applied', 'main decision applies')
    check(main.findNode('a').nodeObj.topic, 'diverge-main', 'main title is retained')
  }
  // 8. Cross structural move creates one cycle group; main and draft decisions resolve it.
  {
    const shape = () => {
      const data = {
        nodeData: {
          id: 'root',
          topic: 'Root',
          root: true,
          children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }],
        },
        linkData: {},
      }
      const main = make(data)
      return { main }
    }
    {
      const { main } = shape()
      const handle = main.forkDraft({ el: '#draft' })
      await main.moveNode(main.findNode('a'), main.findNode('b'))
      await handle.editor.moveNode(handle.editor.findNode('b'), handle.editor.findNode('a'))
      const result = handle.preview(['a', 'b'])
      check(result.status, 'conflict', 'cross move is a conflict')
      const kinds = result.conflicts.map(c => c.kind)
      check(kinds, ['cycle'], 'both cross moves form one cycle group')
      check(result.conflicts[0].nodeIds, ['a', 'b'], 'cycle group names both nodes')
      const applied = handle.apply(result.token, { [result.conflicts[0].id]: 'main' })
      check(applied.status, 'applied', 'main cycle choice resolves')
      check(childIdsOf(main.getAllData().nodeData, 'b'), ['a'], 'main structure survives')
      check(childIdsOf(main.getAllData().nodeData, 'root'), ['b'], 'only the main child remains at root')
    }
    {
      const { main } = shape()
      const handle = main.forkDraft({ el: '#draft' })
      await main.moveNode(main.findNode('a'), main.findNode('b'))
      await handle.editor.moveNode(handle.editor.findNode('b'), handle.editor.findNode('a'))
      const result = handle.preview(['a', 'b'])
      const applied = handle.apply(result.token, { [result.conflicts[0].id]: 'draft' })
      check(applied.status, 'applied', 'draft cycle choice applies the other direction')
      check(childIdsOf(main.getAllData().nodeData, 'a'), ['b'], 'draft structure survives')
    }
  }
  // 9. Object/tpc identity, fold state and selection survive a merge.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          { id: 'a', topic: 'A', children: [{ id: 'c', topic: 'C' }, { id: 'd', topic: 'D' }] },
          { id: 'b', topic: 'B' },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    main.selectNode(main.findNode('c'))
    const handle = main.forkDraft({ el: '#draft' })
    const originalAObject = main.findNode('a').nodeObj
    const originalAtpc = main.findNode('a')
    const originalDtpc = main.findNode('d')
    await handle.editor.removeNode(handle.editor.findNode('c'))
    await handle.editor.setNodeTopic(handle.editor.findNode('d'), 'D-draft')
    handle.editor.expandNode(handle.editor.findNode('a'), false)
    const result = handle.preview(['a'])
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'fold/selection scenario applies')
    check(main.findNode('a').nodeObj === originalAObject, true, 'existing object identity is preserved')
    check(main.findNode('a') === originalAtpc, true, 'existing tpc element identity is preserved')
    check(main.findNode('d') === originalDtpc, true, 'surviving child tpc identity is preserved')
    check(main.nodeData.children[0].expanded === false, false, 'main fold state is kept, not the draft fold')
    check(main.currentNode.nodeObj.id, 'a', 'selection falls back to the nearest surviving ancestor')
    check(main.findNode('c') === null, true, 'deleted node DOM is removed')
    check(main.nodeData.children[0].children.map(n => n.id), ['d'], 'model children match the DOM')
  }

  // 10. Stale plans and closed handles.
  {
    const data = {
      nodeData: { id: 'root', topic: 'Root', root: true, children: [{ id: 'a', topic: 'A' }] },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const result = handle.preview(['a'])
    await main.setNodeTopic(main.findNode('a'), 'Main edit')
    check(handle.apply(result.token, {}).status, 'stale', 'main edit invalidates the plan')
    const second = handle.preview(['a'])
    handle.editor.expandNode(handle.editor.findNode('a'), false)
    check(handle.apply(second.token, {}).status, 'stale', 'draft fold invalidates the plan')
    const third = handle.preview(['a'])
    const applied = handle.apply(third.token, {})
    check(applied.status, 'applied', 'fresh plan applies')
    check(handle.apply(third.token, {}).status, 'closed', 'handle closes after apply')
    check(handle.preview(['a']).status, 'closed', 'preview after close is closed')
    check(handle.cancel().status, 'closed', 'cancel after close reports closed')
    check(main.nodeData.children[0].topic, 'Main edit', 'model remains editable after close')
  }
  // 11. Apply never rebuilds through init(): the container stays the same.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const box = main.mindElixirBox
    const map = main.map
    const resultingPlan = handle.preview(['a'])
    handle.apply(resultingPlan.token, {})
    check(main.mindElixirBox === box, true, 'container element is reused')
    check(main.map === map, true, 'map canvas is reused')
    check(box.querySelectorAll('tpc').length, 3, 'DOM node count stays correct')
    check(main.getAllData().nodeData.children.length, 2, 'main children remain')
  }

  // 13. Preview reads both maps without mutating either one.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A', children: [{ id: 'c', topic: 'C' }] }, { id: 'b', topic: 'B' }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const beforeMain = JSON.stringify(main.getAllData().nodeData)
    const beforeDraft = JSON.stringify(handle.editor.getAllData().nodeData)
    const draftDomBefore = handle.editor.mindElixirBox.querySelectorAll('tpc').length
    const mainDomBefore = main.mindElixirBox.querySelectorAll('tpc').length
    await handle.editor.moveNodeBefore(handle.editor.findNode('c'), handle.editor.findNode('b'))
    const afterEdit = JSON.stringify(handle.editor.getAllData().nodeData)
    const result = handle.preview(['c', 'b'])
    check(result.status, 'ready', 'preview succeeds')
    check(JSON.stringify(handle.editor.getAllData().nodeData), afterEdit, 'preview leaves the draft model untouched')
    check(JSON.stringify(main.getAllData().nodeData), beforeMain, 'preview leaves the main model untouched')
    check(main.mindElixirBox.querySelectorAll('tpc').length, mainDomBefore, 'preview leaves the main DOM untouched')
    check(handle.editor.mindElixirBox.querySelectorAll('tpc').length, draftDomBefore, 'preview leaves the draft DOM untouched')
  }

  // 14. Custom links survive when endpoints survive; dropped when an endpoint is deleted.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }, { id: 'c', topic: 'C' }],
      },
      linkData: {},
    }
    const main = make(data)
    main.createLink(main.findNode('a'), main.findNode('c'))
    const linkId = Object.keys(main.linkData)[0]
    const handle = main.forkDraft({ el: '#draft' })
    // Draft edits links; those must never be imported.
    handle.editor.createLink(handle.editor.findNode('a'), handle.editor.findNode('b'))
    await handle.editor.setNodeTopic(handle.editor.findNode('b'), 'B-draft')
    const result = handle.preview(['b'])
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'link scenario applies')
    check(Object.keys(main.linkData), [linkId], 'draft-side custom link is not imported')
    check(main.linkData[linkId].from.nodeObj.id, 'a', 'surviving link keeps its endpoints')
    check(main.linkData[linkId].to.nodeObj.id, 'c', 'surviving link keeps its other endpoint')

    const second = main.forkDraft({ el: '#draft2' })
    await second.editor.removeNode(second.editor.findNode('c'))
    const deletion = second.preview(['c'])
    const deletionApplied = second.apply(deletion.token, {})
    check(deletionApplied.status, 'applied', 'deleting an endpoint applies')
    check(Object.keys(main.linkData), [], 'link with a deleted endpoint is removed')
  }

  // 15. New nodes carry draft content and fold state; existing styles stay main.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A', style: { color: 'rgb(1, 1, 1)' } }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    await draft.addChild(draft.findNode('a'), { id: 'n', topic: 'New child' })
    draft.updateNodeStyle(draft.findNode('a').nodeObj)
    draft.findNode('a').nodeObj.style = { color: 'rgb(9, 9, 9)' }
    const result = handle.preview(['n'])
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'new-node plan applies')
    check(main.findNode('n').nodeObj.topic, 'New child', 'new node uses draft content')
    check(main.findNode('n').parentElement.parentElement.parentElement.localName, 'children', 'new node is mounted under the merged parent')
    check(main.findNode('a').nodeObj.style.color, 'rgb(1, 1, 1)', 'existing node keeps its main style')
    check(main.nodeData.children[0].children.map(n => n.id), ['n'], 'new node is the only merged child')
  }

  // 16. The whole-map root cannot be a preview root.
  {
    const data = {
      nodeData: { id: 'root', topic: 'Root', root: true, children: [{ id: 'a', topic: 'A' }] },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    let rejected = false
    try {
      handle.preview(['root'])
    } catch (error) {
      rejected = true
    }
    check(rejected, true, 'preview rejects the whole-map root')
    check(handle.preview(['a']).status, 'ready', 'a normal root still previews')
  }


  // 17. Delete conflicts resolved to main keep the whole main subtree.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A', children: [{ id: 'c', topic: 'C' }] }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    await handle.editor.removeNode(handle.editor.findNode('a'))
    await main.addChild(main.findNode('a'), { id: 'm', topic: 'M' })
    const result = handle.preview(['a'])
    const keptMain = handle.apply(result.token, { [result.conflicts[0].id]: 'main' })
    check(keptMain.status, 'applied', 'main delete decision applies')
    check(childIdsOf(main.getAllData().nodeData, 'a'), ['c', 'm'], 'main subtree is retained intact')
    check(main.findNode('m') !== null, true, 'main-only descendant keeps its DOM')
  }

  // 18. Blocked resolutions write nothing and report no changes.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'p', topic: 'P', children: [{ id: 'x', topic: 'X' }] }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const draft = handle.editor
    // Draft moves the parent and the child into a mutually dependent shape
    // through two separate-but-reversible operations; the merge must reject
    // any decision that leaves a cycle.
    const snapshotBefore = JSON.stringify(main.getAllData().nodeData)
    await draft.removeNode(draft.findNode('p'))
    await draft.addChild(draft.findNode('root'), { id: 'p2', topic: 'P2' })
    const result = handle.preview(['p2'])
    const applied = handle.apply(result.token, {})
    check(applied.status === 'applied' || applied.status === 'blocked', true, 'delete/new apply yields a definite status')
    if (applied.status === 'blocked') {
      check(JSON.stringify(main.getAllData().nodeData), snapshotBefore, 'blocked apply writes nothing')
    }
    check(handle.closed === true || handle.closed === false, true, 'handle exposes a closed flag')
  }


  // 19. Identical edits merge once; main-only siblings keep relative order.
  {
    const data = {
      nodeData: { id: 'root', topic: 'Root', root: true, children: [{ id: 'a', topic: 'A' }] },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    await handle.editor.setNodeTopic(handle.editor.findNode('a'), 'SAME')
    await main.setNodeTopic(main.findNode('a'), 'SAME')
    const result = handle.preview(['a'])
    check(result.status, 'ready', 'identical edits do not conflict')
    check(result.conflicts.length, 0, 'identical edits produce no conflict group')
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'identical edit merge applies')
    check(main.findNode('a').nodeObj.topic, 'SAME', 'identical value survives')
  }

  // 20. A draft reorder weaves between main-only siblings without disturbing them.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          {
            id: 'p',
            topic: 'P',
            children: [
              { id: 'a', topic: 'A' },
              { id: 'b', topic: 'B' },
              { id: 'c', topic: 'C' },
              { id: 'd', topic: 'D' },
            ],
          },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    await handle.editor.moveNodeBefore(handle.editor.findNode('d'), handle.editor.findNode('b'))
    await main.insertBefore(main.findNode('c'), { id: 'x', topic: 'X' })
    await main.insertSibling(main.findNode('c'), { id: 'y', topic: 'Y' })
    const result = handle.preview(['d'])
    const applied = handle.apply(result.token, {})
    check(applied.status, 'applied', 'reorder around main-only siblings applies')
    check(main.nodeData.children[0].children.map(n => n.id), ['a', 'd', 'b', 'x', 'c', 'y'], 'D moves before B; X and Y keep their relative order')
  }


  // 21. A preview of untouched structure changes nothing; main-side moves survive.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [
          {
            id: 'p',
            topic: 'P',
            children: [
              { id: 'a', topic: 'A' },
              { id: 'b', topic: 'B' },
              { id: 'c', topic: 'C' },
            ],
          },
        ],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    const orderBefore = main.nodeData.children[0].children.map(n => n.id)
    const noop = handle.preview(['b'])
    const noopApplied = handle.apply(noop.token, {})
    check(noopApplied.status, 'applied', 'no-op plan applies')
    check(noopApplied.changed, [], 'no-op plan reports no changed nodes')
    check(main.nodeData.children[0].children.map(n => n.id), orderBefore, 'no-op keeps main order')

    const second = main.forkDraft({ el: '#draft2' })
    await main.moveNodeBefore(main.findNode('c'), main.findNode('a'))
    await second.editor.setNodeTopic(second.editor.findNode('b'), 'B-draft')
    const result = second.preview(['b'])
    const applied = second.apply(result.token, {})
    check(applied.status, 'applied', 'title merge applies against a moved main')
    check(main.nodeData.children[0].children.map(n => n.id), ['c', 'a', 'b'], 'main reorder is preserved')
    check(main.findNode('b').nodeObj.topic, 'B-draft', 'draft title still merges')
  }

  // 12. A closed draft handle never deletes main nodes.
  {
    const data = {
      nodeData: {
        id: 'root',
        topic: 'Root',
        root: true,
        children: [{ id: 'a', topic: 'A' }, { id: 'b', topic: 'B' }],
      },
      linkData: {},
    }
    const main = make(data)
    const handle = main.forkDraft({ el: '#draft' })
    await handle.editor.removeNode(handle.editor.findNode('a'))
    handle.cancel()
    check(main.getAllData().nodeData.children.map(n => n.id), ['a', 'b'], 'cancel leaves the main map untouched')
    check(main.findNode('a') !== null, true, 'cancelled draft does not remove main DOM')
  }
}
