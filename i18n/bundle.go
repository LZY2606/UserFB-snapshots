package i18n

import (
	"fmt"
	"os"

	"github.com/nicksnyder/go-i18n/v2/internal/plural"

	"golang.org/x/text/language"
)

// UnmarshalFunc unmarshals data into v.
type UnmarshalFunc func(data []byte, v interface{}) error

// Bundle stores a set of messages and pluralization rules.
// Most applications only need a single bundle
// that is initialized early in the application's lifecycle.
// It is not goroutine safe to modify the bundle while Localizers
// are reading from it.
type Bundle struct {
	defaultLanguage  language.Tag
	unmarshalFuncs   map[string]UnmarshalFunc
	messageTemplates map[language.Tag]map[string]*MessageTemplate
	contracts        map[string]*MessageContract
	pluralRules      plural.Rules
	tags             []language.Tag
	matcher          language.Matcher
}

// artTag is the language tag used for artificial languages
// https://en.wikipedia.org/wiki/Codes_for_constructed_languages
var artTag = language.MustParse("art")

// NewBundle returns a bundle with a default language and a default set of plural rules.
func NewBundle(defaultLanguage language.Tag) *Bundle {
	b := &Bundle{
		defaultLanguage: defaultLanguage,
		pluralRules:     plural.DefaultRules(),
	}
	b.pluralRules[artTag] = b.pluralRules.Rule(language.English)
	b.addTag(defaultLanguage)
	return b
}

// RegisterUnmarshalFunc registers an UnmarshalFunc for format.
func (b *Bundle) RegisterUnmarshalFunc(format string, unmarshalFunc UnmarshalFunc) {
	if b.unmarshalFuncs == nil {
		b.unmarshalFuncs = make(map[string]UnmarshalFunc)
	}
	b.unmarshalFuncs[format] = unmarshalFunc
}

// LoadMessageFile loads the bytes from path
// and then calls ParseMessageFileBytes.
func (b *Bundle) LoadMessageFile(path string) (*MessageFile, error) {
	buf, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	return b.ParseMessageFileBytes(buf, path)
}

// MustLoadMessageFile is similar to LoadMessageFile
// except it panics if an error happens.
func (b *Bundle) MustLoadMessageFile(path string) {
	if _, err := b.LoadMessageFile(path); err != nil {
		panic(err)
	}
}

// ParseMessageFileBytes parses the bytes in buf to add translations to the bundle.
//
// The format of the file is everything after the last ".".
//
// The language tag of the file is everything after the second to last "." or after the last path separator, but before the format.
func (b *Bundle) ParseMessageFileBytes(buf []byte, path string) (*MessageFile, error) {
	messageFile, err := ParseMessageFileBytes(buf, path, b.unmarshalFuncs)
	if err != nil {
		return nil, err
	}
	if err := b.AddMessages(messageFile.Tag, messageFile.Messages...); err != nil {
		return nil, err
	}
	return messageFile, nil
}

// MustParseMessageFileBytes is similar to ParseMessageFileBytes
// except it panics if an error happens.
func (b *Bundle) MustParseMessageFileBytes(buf []byte, path string) {
	if _, err := b.ParseMessageFileBytes(buf, path); err != nil {
		panic(err)
	}
}

// ParseMessageBytes parses the messages in buf using unmarshal and adds them to the bundle for tag.
func (b *Bundle) ParseMessageBytes(tag language.Tag, buf []byte, unmarshal UnmarshalFunc) ([]*Message, error) {
	messages, err := ParseMessageBytes(buf, unmarshal)
	if err != nil {
		return nil, err
	}
	if err := b.AddMessages(tag, messages...); err != nil {
		return nil, err
	}
	return messages, nil
}

// MustParseMessageBytes is similar to ParseMessageBytes
// except it panics if an error happens.
func (b *Bundle) MustParseMessageBytes(tag language.Tag, buf []byte, unmarshal UnmarshalFunc) {
	if _, err := b.ParseMessageBytes(tag, buf, unmarshal); err != nil {
		panic(err)
	}
}

// AddMessages adds messages for a language.
// It is useful if your messages are in a format not supported by ParseMessageFileBytes.
//
// If a message parameter contract is registered for a message, every plural
// form of the message is statically checked against the contract while it is
// being added. Validation happens before the bundle is modified, so a failed
// call leaves all previously loaded messages and contracts unchanged.
func (b *Bundle) AddMessages(tag language.Tag, messages ...*Message) error {
	pluralRule := b.pluralRules.Rule(tag)
	if pluralRule == nil {
		return fmt.Errorf("no plural rule registered for %s", tag)
	}

	// Build the new templates and run all contract checks before touching
	// the bundle, so a load failure cannot leave a partially updated bundle.
	newTemplates := make(map[string]*MessageTemplate, len(messages))
	for _, m := range messages {
		mt := NewMessageTemplate(m)
		if mt == nil {
			continue
		}
		if contract := b.contracts[m.ID]; contract != nil {
			if err := b.checkMessageTemplate(contract, tag, mt); err != nil {
				return err
			}
		}
		newTemplates[m.ID] = mt
	}

	if b.messageTemplates == nil {
		b.messageTemplates = map[language.Tag]map[string]*MessageTemplate{}
	}
	if b.messageTemplates[tag] == nil {
		b.messageTemplates[tag] = map[string]*MessageTemplate{}
		b.addTag(tag)
	}
	for id, mt := range newTemplates {
		b.messageTemplates[tag][id] = mt
	}
	return nil
}

// allPluralForms is the fixed CLDR plural form order used when checking
// every branch of a message against a contract.
var allPluralForms = []plural.Form{plural.Zero, plural.One, plural.Two, plural.Few, plural.Many, plural.Other}

func (b *Bundle) checkMessageTemplate(contract *MessageContract, tag language.Tag, mt *MessageTemplate) error {
	for _, form := range allPluralForms {
		t := mt.PluralTemplates[form]
		if t == nil {
			continue
		}
		if err := contract.checkTemplate(tag, form, t.Src, t.LeftDelim, t.RightDelim); err != nil {
			return err
		}
	}
	return nil
}

// MustAddMessages is similar to AddMessages except it panics if an error happens.
func (b *Bundle) MustAddMessages(tag language.Tag, messages ...*Message) {
	if err := b.AddMessages(tag, messages...); err != nil {
		panic(err)
	}
}

// RegisterMessageContracts declares parameter contracts for messages.
//
// A contract applies to the message with the same ID in every language and
// every plural form; all translations of that message are statically checked
// against the contract. Messages without a contract keep the existing
// behavior.
//
// Contracts should be registered before messages are loaded: registering a
// contract also validates every already-loaded translation of the message,
// and on failure no contracts or messages are changed.
func (b *Bundle) RegisterMessageContracts(contracts ...*MessageContract) error {
	indexed := make(map[string]*MessageContract, len(contracts))
	for _, c := range contracts {
		if c == nil {
			continue
		}
		if err := c.validateDefinition(); err != nil {
			return err
		}
		if _, dup := indexed[c.ID]; dup {
			return fmt.Errorf("a parameter contract for message %q is registered more than once", c.ID)
		}
		if b.contracts[c.ID] != nil {
			return fmt.Errorf("a parameter contract for message %q is already registered", c.ID)
		}
		indexedContract := *c
		indexedContract.index()
		indexed[c.ID] = &indexedContract
	}

	// Validate every already-loaded translation against the new contracts
	// before committing anything.
	for id, contract := range indexed {
		for tag, templates := range b.messageTemplates {
			if mt := templates[id]; mt != nil {
				if err := b.checkMessageTemplate(contract, tag, mt); err != nil {
					return err
				}
			}
		}
	}

	if b.contracts == nil {
		b.contracts = map[string]*MessageContract{}
	}
	for id, contract := range indexed {
		b.contracts[id] = contract
	}
	return nil
}

// MustRegisterMessageContracts is similar to RegisterMessageContracts except
// it panics if an error happens.
func (b *Bundle) MustRegisterMessageContracts(contracts ...*MessageContract) {
	if err := b.RegisterMessageContracts(contracts...); err != nil {
		panic(err)
	}
}

// MessageContract returns the contract registered for id, or nil if the
// message has no contract.
func (b *Bundle) MessageContract(id string) *MessageContract {
	return b.contracts[id]
}

func (b *Bundle) addTag(tag language.Tag) {
	for _, t := range b.tags {
		if t == tag {
			// Tag already exists
			return
		}
	}
	b.tags = append(b.tags, tag)
	b.matcher = language.NewMatcher(b.tags)
}

// LanguageTags returns the list of language tags
// of all the translations loaded into the bundle
func (b *Bundle) LanguageTags() []language.Tag {
	return b.tags
}

func (b *Bundle) getMessageTemplate(tag language.Tag, id string) *MessageTemplate {
	templates := b.messageTemplates[tag]
	if templates == nil {
		return nil
	}
	return templates[id]
}
