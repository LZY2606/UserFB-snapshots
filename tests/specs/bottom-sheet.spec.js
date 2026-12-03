/* eslint-disable */

afterEach(function () {
  if (this.currentTest.state === 'failed') {
    Cypress.runner.stop()
  }
});

const touch = (target, type, clientY) => {
  cy.wrap(target).trigger(type, {
    touches: [{ clientX: 200, clientY }],
    changedTouches: [{ clientX: 200, clientY }],
    bubbles: true,
    cancelable: true
  })
}

describe('Bottom Sheet', function () {

  it('should load the interactive page', () => {
    cy.visit('/bottom-sheet.html')
  })

  it('keeps the ordinary centered modal centered and sheet-free', () => {
    cy.get('#trigger-centered').click()
    cy.get('#modal-centered .modal__overlay').should('be.visible')
    cy.get('#modal-centered').should('not.have.class', 'micromodal-bottom-sheet')
    cy.get('#modal-centered .modal__container').should('not.have.attr', 'data-sheet-height')
    cy.get('#modal-centered .modal__close').click()
  })

  it('opens as a bottom sheet docked at the initial half stop', () => {
    cy.get('#trigger-sheet').click()
    cy.get('#sheet-1').should('have.class', 'micromodal-bottom-sheet')
    cy.get('#sheet-1').should('have.attr', 'aria-hidden', 'false')
    cy.get('#sheet-1').should('have.attr', 'data-sheet-stop', '1')
    cy.get('#sheet-1 .modal__container').invoke('css', 'height').should('not.equal', '0px')
  })

  it('recomputes stops from the visual viewport, not the layout viewport', () => {
    cy.window().then(win => {
      const sheet = win.document.getElementById('sheet-1')
      const controller = sheet.__micromodalSheet
      expect(controller.visibleHeight).to.equal(win.visualViewport ? win.visualViewport.height : win.innerHeight)
      const [content, half, full] = controller.stops
      expect(content).to.be.at.most(half)
      expect(half).to.be.at.most(full)
      expect(full).to.be.at.most(controller.visibleHeight)
    })
  })

  it('snaps programmatically between all three stops', () => {
    cy.window().then(win => {
      const sheet = win.document.getElementById('sheet-1')
      const controller = sheet.__micromodalSheet
      controller.snapTo(0)
      expect(sheet.getAttribute('data-sheet-stop')).to.equal('0')
      controller.snapTo(2)
      expect(sheet.getAttribute('data-sheet-stop')).to.equal('2')
      controller.snapTo(1)
      expect(sheet.getAttribute('data-sheet-stop')).to.equal('1')
    })
  })

  it('preserves the stop level when the visible height shrinks (soft keyboard)', () => {
    cy.window().then(win => {
      const sheet = win.document.getElementById('sheet-1')
      const controller = sheet.__micromodalSheet
      cy.stub(controller, 'getViewportHeight').returns(400)
      controller.relayout(true)
      expect(controller.visibleHeight).to.equal(400)
      expect(sheet.getAttribute('data-sheet-stop')).to.equal('1')
      expect(parseInt(sheet.querySelector('.modal__container').style.height, 10)).to.be.at.most(400)
    })
  })

  it('lets the inner scroll region own a downward gesture when not scrolled to top', () => {
    cy.get('#sheet-1 .micromodal-sheet__content').then(content => {
      content[0].scrollTop = 100
      touch(content, 'touchstart', 400)
      touch(content, 'touchmove', 460)
      touch(content, 'touchend', 460)
      cy.get('#sheet-1').should('have.attr', 'data-sheet-stop', '1')
      content[0].scrollTop = 0
    })
  })

  it('takes over the gesture at scroll top and never hands it back', () => {
    cy.get('#sheet-1 .micromodal-sheet__content').then(content => {
      content[0].scrollTop = 0
      touch(content, 'touchstart', 400)
      touch(content, 'touchmove', 440) // down: sheet takes over
      touch(content, 'touchmove', 360) // back up: still a sheet drag
      touch(content, 'touchend', 360)
      cy.get('#sheet-1').should('have.attr', 'aria-hidden', 'false')
    })
  })

  it('snaps back to the nearest stop on touchcancel without closing', () => {
    cy.get('#sheet-1 .micromodal-sheet__handle').then(handle => {
      touch(handle, 'touchstart', 300)
      touch(handle, 'touchmove', 700)
      touch(handle, 'touchcancel', 700)
      cy.get('#sheet-1').should('have.attr', 'aria-hidden', 'false')
      cy.get('#sheet-1').invoke('attr', 'data-sheet-stop').should('match', /^[012]$/)
    })
  })

  it('closes through the existing flow only after dragging past the threshold', () => {
    cy.get('#sheet-1 .micromodal-sheet__handle').then(handle => {
      touch(handle, 'touchstart', 300)
      touch(handle, 'touchmove', 820)
      touch(handle, 'touchend', 820)
      cy.get('#sheet-1').should('have.attr', 'aria-hidden', 'true')
      cy.get('#sheet-1').should('not.have.class', 'micromodal-bottom-sheet')
    })
  })

  it('still reaches the content stop but never closes when drag-to-close is disabled', () => {
    cy.get('#disable-drag-close').check()
    cy.get('#trigger-sheet').click()
    cy.get('#sheet-1 .micromodal-sheet__handle').then(handle => {
      touch(handle, 'touchstart', 200)
      touch(handle, 'touchmove', 900)
      touch(handle, 'touchend', 900)
      cy.get('#sheet-1').should('have.attr', 'aria-hidden', 'false')
      cy.get('#sheet-1').should('have.attr', 'data-sheet-stop', '0')
    })
    cy.get('#sheet-1 .modal__close').click()
    cy.get('#disable-drag-close').uncheck()
  })

})
