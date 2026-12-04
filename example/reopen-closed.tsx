import * as React from 'react';
import { createRoot } from "react-dom/client";
import {DockLayout, LayoutBase, TabBase, TabData} from '../src';

let defaultLayout: LayoutBase = {
  dockbox: {
    mode: 'horizontal',
    children: [
      {
        mode: 'vertical',
        children: [
          {
            id: 'top-left',
            tabs: [{id: 't1'}, {id: 't2'}],
            activeId: 't1',
          },
          {
            id: 'bottom-left',
            tabs: [{id: 't3'}, {id: 't4'}],
          },
        ]
      },
      {
        id: 'right',
        tabs: [{id: 't5'}, {id: 't6'}],
      },
    ]
  },
  floatbox: {
    mode: 'float',
    children: [
      {id: 'float', tabs: [{id: 't7'}], x: 320, y: 180, w: 300, h: 220},
    ]
  },
};

let tabContent = (id: string, value?: unknown) => (
  <div>
    <p>Content of <b>{id}</b></p>
    {value === undefined ? null : <p>Loaded with revision {String(value)}</p>}
    <p>Close this tab, then use Reopen Closed Tab in the toolbar.</p>
  </div>
);

let tabs = {
  t1: {title: 'Tab 1', content: tabContent('t1'), closable: true},
  t2: {title: 'Tab 2', content: tabContent('t2'), closable: true},
  t3: {title: 'Tab 3', content: tabContent('t3'), closable: true},
  t4: {title: 'Tab 4', content: tabContent('t4'), closable: true},
  t5: {title: 'Tab 5', content: tabContent('t5'), closable: true},
  t6: {title: 'Tab 6', content: tabContent('t6'), closable: true},
  t7: {title: 'Floating Tab', content: tabContent('t7'), closable: true},
};

interface DemoState {
  result: string;
  delay: number;
  fail: boolean;
}

class Demo extends React.Component<{}, DemoState> {
  dockLayout: DockLayout;

  getRef = (r: DockLayout) => {
    this.dockLayout = r;
  };

  state: DemoState = {result: '', delay: 0, fail: false};

  private attempt = 0;

  // A slow loader that simulates loading the tab content from a backend.
  loadClosedTab = (savedTab: TabBase): TabData | Promise<TabData> => {
    const id = String(savedTab.id);
    const attempt = ++this.attempt;
    const build = (): TabData => ({
      id,
      title: `Tab ${id.replace(/^t/, '')} (loaded)`,
      closable: true,
      content: tabContent(id, attempt),
    });
    if (this.state.delay <= 0) {
      return build();
    }
    const {delay, fail} = this.state;
    return new Promise<TabData>((resolve, reject) => {
      setTimeout(() => {
        if (fail) {
          reject(new Error(`Failed to load ${id}`));
        } else {
          resolve(build());
        }
      }, delay);
    });
  };

  reopen = async () => {
    const result = await this.dockLayout.reopenClosedTab();
    this.setState({result});
  };

  render() {
    return (
      <div>
        <div className='top-panel'>
          <button className='btn' onClick={this.reopen}>Reopen Closed Tab</button>
          <span style={{marginLeft: 12}}>Result: <b data-reopen-result={this.state.result}>{this.state.result || '-'}</b></span>
          <label style={{marginLeft: 12}}>
            Load delay:
            <select value={this.state.delay}
                    onChange={(e) => this.setState({delay: Number(e.target.value)})}>
              <option value={0}>none</option>
              <option value={300}>300 ms</option>
              <option value={1200}>1200 ms</option>
            </select>
          </label>
          <label style={{marginLeft: 12}}>
            <input type='checkbox' checked={this.state.fail}
                   onChange={(e) => this.setState({fail: e.target.checked})}/>
            fail load
          </label>
        </div>
        <DockLayout ref={this.getRef} defaultLayout={defaultLayout} tabs={tabs}
                    loadClosedTab={this.loadClosedTab}
                    style={{position: 'absolute', left: 10, top: 60, right: 10, bottom: 10}}/>
      </div>
    );
  }
}

createRoot(document.getElementById("app")).render(<React.StrictMode><Demo/></React.StrictMode>);
