// Native DOM class adapter used by the source export's Node loader.
export default function elementClass(input) {
  let element=input?.nodeType?input:input?.el||document.body;
  if(typeof element==='string') element=document.querySelector(element);
  return {
    add(name){element?.classList.add(name);},
    remove(name){element?.classList.remove(name);},
    has(name){return element?element.classList.contains(name):undefined;},
    toggle(name){element?.classList.toggle(name);},
  };
}
