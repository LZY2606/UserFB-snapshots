/******************************************************************************
**  MODULE:        MATHEXPR.H
**  PROJECT:       EPANET-MSX
**  DESCRIPTION:   header file for the math expression parser in mathexpr.c.
**  COPYRIGHT:     Copyright (C) 2007 Feng Shang, Lewis Rossman, and James Uber.
**                 All Rights Reserved. See license information in LICENSE.TXT.
**  AUTHORS:       L. Rossman, US EPA - NRMRL
**                 F. Shang, University of Cincinnati
**                 J. Uber, University of Cincinnati
**                 K. Arrowood, Xylem intern
**  VERSION:       1.1.00
**  LAST UPDATE:   Refer to git history
******************************************************************************/

//  One compact bytecode operation (same semantics as an ExprNode postfix
//  entry; the flat array is evaluated in a tight loop without linked-list
//  pointer chasing).
typedef struct MathOp
{
    int    opcode;                // operator code (see mathexpr.c)
    int    ivar;                  // variable index for opcode 8
    double fvalue;                // constant value for opcode 7
} MathOp;

//  Node in a tokenized math expression list
struct ExprNode
{
    int    opcode;                // operator code
    int    ivar;                  // variable index
    double fvalue;                // numerical value
    struct ExprNode *prev;        // previous node
    struct ExprNode *next;        // next node
    MathOp *bc;                   // compact flat bytecode (head node only)
    int    nbc;                   // number of bytecode operations
};
typedef struct ExprNode MathExpr;

// Opaque Pointer
typedef struct Project *MSXproject;

//  Creates a tokenized math expression from a string
MathExpr* mathexpr_create(MSXproject MSX, char* s, int (*getVar) (MSXproject, char *));

//  Builds the compact flat bytecode for an expression (idempotent).  Must be
//  called after all object setup is complete, since some legacy index
//  fix-ups touch the parsed nodes while terms are being added.
void mathexpr_compile(MathExpr* expr);

//  Evaluates a tokenized math expression
double mathexpr_eval(MSXproject MSX, MathExpr* expr, double (*getVal) (MSXproject, int));

//  Deletes a tokenized math expression
void  mathexpr_delete(MathExpr* expr);

// Returns reconstructed string version of a tokenized expression              //1.1.00
char * mathexpr_getStr(MathExpr* expr, char* exprStr,
                       char * (*getVariableStr) (int, char *));
