const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
// Explicit host services for offline model execution. No browser UI is run.
const context = {
  console, setTimeout, clearTimeout,
  Asc: {c_oAscFill: {},c_oAscSizeRelFromH:{},c_oAscSizeRelFromV:{}},
  AscDFH: {}, AscCommonSlide: {}, AscFormat: {}, AscWord: {}, AscCommonWord: {ParaDrawing:function(){}},
  AscFonts: {CFontManager:function(){this.Initialize=()=>{};this.SetHintsProps=()=>{};}},
  AscCommon: {CTree: function(){}, CLock:function(){}, AscBrowser:{isSailfish:false,isEmulateDevicePixelRatio:false},
    isRealObject: x => x !== null && typeof x === 'object',
    g_oIdCounter:{m_bLoad:true,IsLoad(){return this.m_bLoad;},Get_NewId:(()=>{let n=0;return()=>String(++n);})()},
    CreateDurableId:(()=>{let n=0;return()=>++n;})(),
    g_oTableId:{objects:new Map(),off:false,Add(o,id){if(!this.off)this.objects.set(id,o);},
      Get_ById(id){return this.objects.get(id);},TurnOff(){this.off=true;},TurnOn(){this.off=false;}},
    c_oAscSizeRelFromH:{},c_oAscSizeRelFromV:{},global_mouseEvent:{},
    g_oAutoShapesTypes: {},
    g_specialPasteHelper:{specialPasteStart:false,pasteStart:false,SpecialPasteButton_Hide(){}},
  },
  editor: {binaryChanges:false}, document: {}, navigator: {userAgent:'offline-model'},
};
context.window = context;
context.isRealObject = context.AscCommon.isRealObject;
// Excluded Word content kinds are only used by History's instanceof dispatch.
for(const name of ['CDocument','CDocumentContent','Paragraph','ParaRun','ParaHyperlink','CTable','CTableRow'])
  context[name] = function ExcludedWordKind(){};
context.AscFormat.CDrawingDocContent = function ExcludedDrawingText(){};
vm.createContext(context);
const root = path.resolve(__dirname,'..');
function load(p) {vm.runInContext(fs.readFileSync(path.join(root,p),'utf8'),context,{filename:p});}
load('common/commonDefines.js');
load('common/HistoryCommon.js');
load('common/Drawings/GraphicsBase.js');
load('common/Drawings/Metafile.js');
load('common/Drawings/DrawingsChanges.js');
load('common/Drawings/Format/Format.js');
load('word/Editor/History.js');
load('common/Drawings/Format/GraphicObjectBase.js');
load('common/Drawings/Format/TextBody.js');
load('common/Drawings/Format/Shape.js');
load('common/Drawings/Format/Image.js');
load('common/Drawings/CommonController.js');
load('common/Drawings/Format/GroupShape.js');
load('slide/Editor/Format/ShapePrototype.js');
load('slide/Editor/Format/SlideBase.js');
load('slide/Editor/Format/Layout.js');
load('slide/Editor/Format/SlideMaster.js');
load('slide/Editor/Format/Slide.js');
module.exports = context;
// Fixture construction writes the original model fields while history is off.
context.makePage = function(Kind) {
  const o = Object.create(Kind.prototype);
  context.AscFormat.CBaseFormatObject.call(o);
  o.cSld = {spTree:[],name:''};
  o.kind = Kind === context.AscCommonSlide.Slide ? context.AscFormat.TYPE_KIND.SLIDE :
    Kind === context.AscCommonSlide.SlideLayout ? context.AscFormat.TYPE_KIND.LAYOUT : context.AscFormat.TYPE_KIND.MASTER;
  o.recalcInfo = {recalculateBackground:true,recalculateSpTree:true};
  o.Width=254;o.Height=190.5;
  o.hf = null;
  return o;
};
context.makeShape = function(parent, index, values) {
  const f=context.AscFormat;
  const s=new f.CShape();
  s.parent=parent;
  s.nvSpPr=new f.UniNvPr();
  s.nvSpPr.nvPr.ph=new f.Ph();
  s.nvSpPr.nvPr.ph.type=f.phType_obj;
  s.nvSpPr.nvPr.ph.idx=index;
  s.spPr=new f.CSpPr();s.spPr.parent=s;
  if(values){
    const x=new f.CXfrm();x.parent=s.spPr;
    Object.assign(x,{offX:values[0],offY:values[1],extX:values[2],extY:values[3],rot:0,flipH:false,flipV:false});
    s.spPr.xfrm=x;
  }
  parent.cSld.spTree.push(s);
  return s;
};
