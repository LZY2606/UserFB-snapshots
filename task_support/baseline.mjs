export async function run({MindElixir,E,document,check}){
 const data={nodeData:{id:'root',topic:'Root',root:true,children:[{id:'a',topic:'A',children:[{id:'c',topic:'C'}]},{id:'b',topic:'B'}]},linkData:{}};
 const editor=new MindElixir({el:'#main',data,direction:1,contextMenu:false,toolBar:false,nodeMenu:false,keypress:false,draggable:false,allowUndo:false});
 const oldLog=console.log; console.log=()=>{};try{editor.init()}finally{console.log=oldLog}
 check(editor.nodeData.children.map(n=>n.id),['a','b'],'initial model');
 check(E('a').nodeObj,editor.nodeData.children[0],'real tpc is bound to object');
 await editor.setNodeTopic(E('c'),'Changed');
 check(editor.getAllData().nodeData.children[0].children[0].topic,'Changed','title export');
 const a=E('a'),c=E('c');await editor.moveNode(c,E('b'));
 check(editor.nodeData.children[1].children[0].id,'c','move parent');
 check(c.nodeObj.parent.id,'b','parent pointer');
 check(E('c'),c,'move keeps tpc');
 check(E('a'),a,'unmoved tpc survives');
 check(editor.getAllData().nodeData.children[0].children.length,0,'export omits old edge');
 editor.selectNode(E('b'));check(editor.currentNode.nodeObj.id,'b','selection');
 editor.expandNode(E('b'),false);check(editor.nodeData.children[1].expanded,false,'collapse');
 editor.expandNode(E('b'),true);check(E('c').nodeObj.id,'c','expanded child recreated');
 check(typeof editor.forkDraft,'function','draft API is attached to the instance');
 check(document.querySelectorAll('tpc').length,4,'real DOM node count');
 const second=new MindElixir({el:'#draft',data:editor.getAllData(),direction:1,contextMenu:false,toolBar:false,nodeMenu:false,keypress:false,draggable:false,allowUndo:false});
 const quiet=console.log;console.log=()=>{};try{second.init()}finally{console.log=quiet}
 const secondA=second.mindElixirBox.querySelector('[data-nodeid=mea]');
 check(secondA===E('a'),false,'global lookup still returns first map');
 check(secondA.nodeObj===E('a').nodeObj,false,'distinct model objects');
 check(second.nodeData.children[0].parent,second.nodeData,'second parent points to own root');
 console.log('BASELINE_MINDMAP_OK assertions=16; layout and browser pointer input not measured');
}
